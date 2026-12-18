#include "FormAViewHost.hpp"

#if defined(__linux__)

#include <QMetaObject>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QSocketNotifier>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <limits>
#include <poll.h>
#include <unistd.h>

namespace lcn::qt_host {
namespace {

inline constexpr std::int64_t kWithdrawWaitMs = 500;  // [PRESENTATION-PROFILE.md §6 l.206]

std::int64_t monotonicMs()
{
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1000 + static_cast<std::int64_t>(ts.tv_nsec) / 1000000;
}

std::vector<FileFilter> parseFilterList(const QVariantList& list)
{
    std::vector<FileFilter> out;
    out.reserve(static_cast<std::size_t>(list.size()));
    for (const QVariant& item : list) {
        const QVariantMap m = item.toMap();
        FileFilter ff;
        ff.name = m.value(QStringLiteral("name")).toString().toStdString();
        const QVariantList pats = m.value(QStringLiteral("patterns")).toList();
        for (const QVariant& p : pats) {
            ff.patterns.push_back(p.toString().toStdString());
        }
        out.push_back(std::move(ff));
    }
    return out;
}

}  // namespace

FormAViewHost::FormAViewHost(QObject* parent) : QObject(parent)
{
    surface_ = std::make_unique<WaylandViewSurface>(this);
}

FormAViewHost::~FormAViewHost()
{
    dropChannelOnly();
    closeAllFileHandles();
}

void FormAViewHost::onChannelFromMemberThread(
    const char* channelName, const char* peerModule, const char* peerInstanceId, int fd)
{
    // [Q3-C3] Wrap fd immediately in shared_ptr<ScopedFd> so even if Qt is shutting down or this
    // object is destroyed before the queued lambda runs, `fd` is never leaked!
    auto ownedFd = std::make_shared<ScopedFd>(fd);
    if (channelName == nullptr || peerModule == nullptr || peerInstanceId == nullptr || !ownedFd->valid()) {
        return;
    }
    if (std::strcmp(channelName, "surface") != 0) {
        return;
    }
    std::string ch(channelName);
    std::string pm(peerModule);
    std::string pi(peerInstanceId);

    QPointer<FormAViewHost> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, ch = std::move(ch), pm = std::move(pm), pi = std::move(pi), ownedFd = std::move(ownedFd)]() {
            if (!self) return;
            self->handleChannelOnGui(ch, pm, pi, ownedFd);
        },
        Qt::QueuedConnection);
}

void FormAViewHost::onEngineSetup(const char* /*moduleName*/, QQmlEngine* engine)
{
    if (engine != nullptr && engine->rootContext() != nullptr) {
        engine->rootContext()->setContextProperty(QStringLiteral("_lcnFormAHost"), this);
        engine->rootContext()->setContextProperty(QStringLiteral("_lcnViewHost"), this);
    }
}

void FormAViewHost::onMount(const lcn_view_surface_info_t* info)
{
    if (info == nullptr || info->root_object == nullptr) return;
    auto* item = qobject_cast<QQuickItem*>(static_cast<QObject*>(info->root_object));
    if (item == nullptr) return;
    mounted_ = true;
    ++mountGen_;
    rootItem_ = item;
}

void FormAViewHost::onWithdraw(const lcn_view_surface_info_t* /*info*/)
{
    mounted_ = false;

    // [Q3-C3] Disable & destroy QSocketNotifiers FIRST before running bounded synchronous poll().
    readNotifier_.reset();
    writeNotifier_.reset();

    if (channelFd_.valid() && welcomed_) {
        const std::int64_t deadline = monotonicMs() + kWithdrawWaitMs;
        ChannelMessage wd;
        wd.kind = ChannelMsgKind::Withdraw;
        (void)writer_.enqueue(wd);

        // Flush `withdraw` within the single 500 ms CLOCK_MONOTONIC deadline.
        while (writer_.hasPending()) {
            const FlushStatus fs = writer_.flush(channelFd_.get());
            if (fs == FlushStatus::Done || fs == FlushStatus::Error) break;
            const std::int64_t rem = deadline - monotonicMs();
            if (rem <= 0) break;
            struct pollfd pfd{};
            pfd.fd = channelFd_.get();
            pfd.events = POLLOUT;
            const int pr = ::poll(&pfd, 1, static_cast<int>(rem));
            if (pr <= 0) break;
        }

        // Wait for `withdraw_ack` (or EOF / error / remaining deadline), without nested Qt event loop.
        if (!writer_.hasPending()) {
            while (true) {
                ChannelMessage reply;
                const RecvStatus rs = reader_.readNext(channelFd_.get(), reply);
                if (rs == RecvStatus::Message) {
                    if (reply.kind == ChannelMsgKind::WithdrawAck) break;
                    continue;
                }
                if (rs == RecvStatus::Eof || rs == RecvStatus::Error) break;
                const std::int64_t rem = deadline - monotonicMs();
                if (rem <= 0) break;
                struct pollfd pfd{};
                pfd.fd = channelFd_.get();
                pfd.events = POLLIN;
                const int pr = ::poll(&pfd, 1, static_cast<int>(rem));
                if (pr <= 0) break;
            }
        }
    }

    // Detach WaylandViewSurface (unparents rootItem BEFORE destroying QQuickWindow!) & close fds.
    dropChannelOnly();
    closeAllFileHandles();
    rootItem_.clear();
}

void FormAViewHost::handleChannelOnGui(const std::string& /*channelName*/, const std::string& /*peerModule*/,
    const std::string& /*peerInstanceId*/, const std::shared_ptr<ScopedFd>& fd)
{
    // [Q3-C3] Refuse channel if view is already withdrawn or not mounted.
    if (!mounted_ || !rootItem_ || !fd || !fd->valid()) {
        return;
    }
    // Version 1 accepts one active channel; drop any stale channel before attaching the new one.
    dropChannelOnly();

    channelFd_.reset(fd->release());
    if (!setNonBlockingCloExec(channelFd_.get())) {
        dropChannelOnly();
        return;
    }
    reader_ = ChannelStreamReader(ChannelRole::View);
    writer_.clear();
    welcomed_ = false;

    readNotifier_ = std::make_unique<QSocketNotifier>(channelFd_.get(), QSocketNotifier::Read, this);
    connect(readNotifier_.get(), &QSocketNotifier::activated, this, &FormAViewHost::onChannelReadable);

    writeNotifier_ = std::make_unique<QSocketNotifier>(channelFd_.get(), QSocketNotifier::Write, this);
    writeNotifier_->setEnabled(false);
    connect(writeNotifier_.get(), &QSocketNotifier::activated, this, &FormAViewHost::onChannelWritable);

    ChannelMessage hello;
    hello.kind = ChannelMsgKind::Hello;
    hello.versions = {kFormAChannelVersion1};
    enqueueAndFlush(hello);
}

void FormAViewHost::enqueueAndFlush(const ChannelMessage& msg)
{
    if (!channelFd_.valid()) return;
    if (!writer_.enqueue(msg)) {
        dropChannelOnly();
        return;
    }
    onChannelWritable();
}

void FormAViewHost::onChannelWritable()
{
    if (!channelFd_.valid()) return;
    const FlushStatus fs = writer_.flush(channelFd_.get());
    if (fs == FlushStatus::Error) {
        dropChannelOnly();
        return;
    }
    if (writeNotifier_) {
        writeNotifier_->setEnabled(fs == FlushStatus::Again);
    }
}

void FormAViewHost::onChannelReadable()
{
    if (!channelFd_.valid()) return;
    while (channelFd_.valid()) {
        ChannelMessage msg;
        const RecvStatus rs = reader_.readNext(channelFd_.get(), msg);
        if (rs == RecvStatus::Again) return;
        if (rs == RecvStatus::Eof || rs == RecvStatus::Error) {
            dropChannelOnly();
            return;
        }
        handleMessage(std::move(msg));
    }
}

void FormAViewHost::handleMessage(ChannelMessage msg)
{
    if (!welcomed_) {
        if (msg.kind == ChannelMsgKind::Welcome) {
            if (msg.version != kFormAChannelVersion1 || !msg.fd.valid() || !mounted_ || !rootItem_) {
                dropChannelOnly();
                return;
            }
            welcomed_ = true;
            const bool ok = surface_->attach(std::move(msg.fd), rootItem_.data(), [this]() {
                // [PRESENTATION-PROFILE.md §4 l.162-165] Embedder/display ended -> view runs on
                // without a surface!
                dropChannelOnly();
            });
            if (!ok) {
                dropChannelOnly();
                return;
            }
            emit surfaceAttachedChanged(true);
            return;
        }
        if (msg.kind == ChannelMsgKind::Refused) {
            refusedReason_ = QString::fromStdString(msg.reason);
            emit refusedReasonChanged(refusedReason_);
            dropChannelOnly();
            return;
        }
        dropChannelOnly();
        return;
    }

    switch (msg.kind) {
    case ChannelMsgKind::Active:
        if (active_ != msg.active) {
            active_ = msg.active;
            emit activeChanged(active_);
        }
        break;
    case ChannelMsgKind::Density: {
        const QString d = QString::fromStdString(msg.density);
        if (density_ != d) {
            density_ = d;
            emit densityChanged(density_);
        }
        break;
    }
    case ChannelMsgKind::Ping: {
        ChannelMessage pong;
        pong.kind = ChannelMsgKind::Pong;
        pong.seq = msg.seq;
        pong.nonce = msg.nonce;
        enqueueAndFlush(pong);
        break;
    }
    case ChannelMsgKind::PickOk: {
        if (!msg.fd.valid() || openPicks_.size() >= kFormAMaxOpenPickFds || openPicks_.count(msg.id) != 0u) {
            // Exceeded view-side pick cap or duplicate id: close fd and ignore.
            break;
        }
        OpenPick op;
        op.fd = std::move(msg.fd);
        op.size = msg.size;
        op.name = msg.name;
        openPicks_.emplace(msg.id, std::move(op));
        emit pickCompleted(msg.seq, msg.id, QString::fromStdString(msg.name), msg.size);
        break;
    }
    case ChannelMsgKind::PickErr:
        emit pickFailed(msg.seq, QString::fromStdString(msg.code), QString::fromStdString(msg.message));
        break;
    case ChannelMsgKind::SaveOk: {
        if (!msg.fd.valid() || openSaves_.count(msg.id) != 0u) {
            break;
        }
        OpenSave os;
        os.pipeWr = std::move(msg.fd);
        os.maxBytes = msg.maxBytes;
        os.name = msg.name;
        openSaves_.emplace(msg.id, std::move(os));
        emit saveStarted(msg.seq, msg.id, QString::fromStdString(msg.name), msg.maxBytes);
        break;
    }
    case ChannelMsgKind::SaveErr:
        emit saveFailed(msg.seq, QString::fromStdString(msg.code), QString::fromStdString(msg.message));
        break;
    case ChannelMsgKind::SaveCommitOk:
        openSaves_.erase(msg.id);
        emit saveCommitted(msg.seq, msg.id);
        break;
    case ChannelMsgKind::SaveCommitErr:
        openSaves_.erase(msg.id);
        emit saveCommitFailed(msg.seq, msg.id, QString::fromStdString(msg.code), QString::fromStdString(msg.message));
        break;
    case ChannelMsgKind::WithdrawAck:
    default:
        dropChannelOnly();
        break;
    }
}

void FormAViewHost::dropChannelOnly()
{
    const bool wasAttached = surface_ && surface_->isAttached();
    readNotifier_.reset();
    writeNotifier_.reset();
    writer_.clear();
    channelFd_.reset();
    welcomed_ = false;
    if (surface_) {
        surface_->detach();
    }
    if (wasAttached) {
        emit surfaceAttachedChanged(false);
    }
    if (active_) {
        active_ = false;
        emit activeChanged(false);
    }
    // Close active save pipes (an interrupted save cannot commit without the channel).
    openSaves_.clear();
    emit channelDropped();
}

void FormAViewHost::closeAllFileHandles()
{
    openPicks_.clear();
    openSaves_.clear();
}

quint64 FormAViewHost::requestPickFile(const QString& title, const QVariantList& filters)
{
    if (!channelFd_.valid() || !welcomed_) return 0;
    ChannelMessage req;
    req.kind = ChannelMsgKind::PickReq;
    req.seq = nextSeq_++;
    req.title = title.toStdString();
    req.filters = parseFilterList(filters);
    enqueueAndFlush(req);
    return req.seq;
}

QByteArray FormAViewHost::readPickedFile(quint64 id, qint64 offset, int maxBytes)
{
    if (offset < 0 || maxBytes <= 0) return {};
    const auto it = openPicks_.find(id);
    if (it == openPicks_.end() || !it->second.fd.valid()) return {};
    const int capped = std::min(maxBytes, 1024 * 1024);  // 1 MiB bounded chunk [SPEC RUNTIME l.3786]
    QByteArray buf(capped, Qt::Uninitialized);
    ssize_t n = 0;
    do {
        n = ::pread(it->second.fd.get(), buf.data(), static_cast<std::size_t>(capped), static_cast<off_t>(offset));
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return {};
    buf.resize(static_cast<qsizetype>(n));
    return buf;
}

void FormAViewHost::closePickedFile(quint64 id)
{
    if (openPicks_.erase(id) == 0u) return;
    if (channelFd_.valid() && welcomed_) {
        ChannelMessage msg;
        msg.kind = ChannelMsgKind::PickClose;
        msg.id = id;
        enqueueAndFlush(msg);
    }
}

quint64 FormAViewHost::requestSaveFile(const QString& title, const QString& suggestedName, const QVariantList& filters)
{
    if (!channelFd_.valid() || !welcomed_) return 0;
    ChannelMessage req;
    req.kind = ChannelMsgKind::SaveReq;
    req.seq = nextSeq_++;
    req.title = title.toStdString();
    req.name = suggestedName.toStdString();
    req.filters = parseFilterList(filters);
    enqueueAndFlush(req);
    return req.seq;
}

qint64 FormAViewHost::writeSaveData(quint64 id, const QByteArray& bytes)
{
    const auto it = openSaves_.find(id);
    if (it == openSaves_.end() || !it->second.pipeWr.valid()) return -1;
    const char* ptr = bytes.constData();
    std::size_t rem = static_cast<std::size_t>(bytes.size());
    std::size_t total = 0;
    while (rem > 0u) {
        ssize_t n = 0;
        do {
            n = ::write(it->second.pipeWr.get(), ptr + total, rem);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) return -1;
        total += static_cast<std::size_t>(n);
        rem -= static_cast<std::size_t>(n);
    }
    it->second.written += total;
    return static_cast<qint64>(total);
}

quint64 FormAViewHost::finishSave(quint64 id, quint64 totalBytes)
{
    const auto it = openSaves_.find(id);
    if (it == openSaves_.end()) return 0;
    it->second.pipeWr.reset();  // Close write end cleanly so embedder reaches EOF!
    if (!channelFd_.valid() || !welcomed_) {
        openSaves_.erase(it);
        return 0;
    }
    ChannelMessage msg;
    msg.kind = ChannelMsgKind::SaveDone;
    msg.id = id;
    msg.seq = nextSeq_++;
    msg.bytes = totalBytes;
    enqueueAndFlush(msg);
    return msg.seq;
}

void FormAViewHost::abortSave(quint64 id)
{
    if (openSaves_.erase(id) == 0u) return;
    if (channelFd_.valid() && welcomed_) {
        ChannelMessage msg;
        msg.kind = ChannelMsgKind::SaveFailed;
        msg.id = id;
        enqueueAndFlush(msg);
    }
}

bool FormAViewHost::readPickedFileExact(
    quint64 id, quint64 offset, quint32 maxBytes, std::vector<std::uint8_t>& out, std::string& err)
{
    out.clear();
    if (maxBytes == 0u) {
        err = "read length must be positive";
        return false;
    }
    const std::size_t capped = std::min<std::size_t>(maxBytes, std::size_t{1024u} * 1024u);
    const auto maxOff = static_cast<quint64>(std::numeric_limits<off_t>::max());
    if (offset > maxOff || maxOff - offset < capped) {
        err = "read offset out of range";
        return false;
    }
    const auto it = openPicks_.find(id);
    if (it == openPicks_.end() || !it->second.fd.valid()) {
        err = "unknown or closed picked file id";
        return false;
    }
    out.resize(capped);
    ssize_t n = 0;
    do {
        n = ::pread(it->second.fd.get(), out.data(), capped, static_cast<off_t>(offset));
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        out.clear();
        err = std::string("pread failed: ") + std::strerror(errno);
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
    return true;
}

bool FormAViewHost::writeSaveChunk(
    quint64 id, const std::uint8_t* data, std::size_t len, std::uint64_t& totalWrittenOut, std::string& err)
{
    const auto it = openSaves_.find(id);
    if (it == openSaves_.end() || !it->second.pipeWr.valid()) {
        err = "unknown or closed save target id";
        return false;
    }
    if (data == nullptr || len == 0u || len > std::size_t{1024u} * 1024u) {
        err = "save write chunk must be 1..1048576 bytes";
        return false;
    }
    if (len > it->second.maxBytes || it->second.written > it->second.maxBytes - len) {
        err = "save write exceeds max_bytes";
        return false;
    }
    std::size_t total = 0;
    while (total < len) {
        ssize_t n = 0;
        do {
            n = ::write(it->second.pipeWr.get(), data + total, len - total);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) {
            err = std::string("save pipe write failed: ") + (n < 0 ? std::strerror(errno) : "closed");
            return false;
        }
        total += static_cast<std::size_t>(n);
    }
    it->second.written += total;
    totalWrittenOut = it->second.written;
    return true;
}

}  // namespace lcn::qt_host

#endif  // defined(__linux__)
