#include "lcn/qt/embed/FormAChannelHost.hpp"

#include <QMetaObject>
#include <QPointer>
#include <QSocketNotifier>
#include <QTimer>

#include <sys/random.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <map>
#include <string>
#include <utility>

namespace lcn::qt::embed {

namespace {

using lcn::qt_host::ChannelMessage;
using lcn::qt_host::ChannelMsgKind;
using lcn::qt_host::ChannelRole;
using lcn::qt_host::ChannelStreamReader;
using lcn::qt_host::ChannelStreamWriter;
using lcn::qt_host::FlushStatus;
using lcn::qt_host::RecvStatus;
using lcn::qt_host::ScopedFd;

QString makeViewKey(const QString& moduleName, const QString& instanceId)
{
    return moduleName + QLatin1Char('\x1F') + instanceId;
}

std::uint64_t randomUint64()
{
    std::uint64_t val = 0;
    if (::getrandom(&val, sizeof(val), 0) != static_cast<ssize_t>(sizeof(val))) {
        val = 0x9E3779B97F4A7C15ULL;
    }
    return val;
}

}  // namespace

struct FormAChannelHost::Impl {
    enum class State {
        AwaitHello,
        Open,
    };

    struct Session {
        QString key;
        QString moduleName;
        QString instanceId;
        std::uint64_t generation = 0;
        State state = State::AwaitHello;

        ScopedFd fd;
        std::unique_ptr<QSocketNotifier> readNotifier;
        std::unique_ptr<QSocketNotifier> writeNotifier;
        ChannelStreamReader reader{ChannelRole::Embedder};
        ChannelStreamWriter writer;

        std::unique_ptr<QTimer> helloTimer;
        std::unique_ptr<QTimer> heartbeatTimer;
        std::unique_ptr<QTimer> pingDeadlineTimer;

        bool pingInFlight = false;
        std::uint64_t pendingPingSeq = 0;
        std::uint64_t pendingPingNonce = 0;
        std::uint32_t pendingXdgSerial = 0;
        bool channelPongDone = false;
        bool xdgPongDone = false;
        bool reportedUnresponsive = false;
    };

    FormAChannelHost* owner = nullptr;
    QPointer<FormACompositor> compositor;
    QPointer<FormAFileService> fileService;
    FormAChannelHostOptions options;

    QString activeKey;
    QString density;
    std::uint64_t nextGen = 1;
    std::uint64_t nextPingSeq = 1;
    std::map<QString, std::unique_ptr<Session>> sessions;

    void acceptOnGui(const QString& moduleName, const QString& instanceId, ScopedFd fd);
    void onReadable(const QString& key);
    void onWritable(const QString& key);
    void handleMessage(Session& s, ChannelMessage msg);
    void handleHello(Session& s, const ChannelMessage& msg);
    void enqueueAndFlush(Session& s, const ChannelMessage& msg, ScopedFd attachedFd = ScopedFd{});
    void sendRefusedAndClose(Session& s, const std::string& reason);
    void startHeartbeatPing(Session& s);
    void maybeCompletePing(Session& s);
    void onXdgPong(const QString& moduleName, const QString& instanceId, std::uint32_t serial);
    void closeSession(const QString& key, bool withdrawn, const QString& reason);
};

void FormAChannelHost::Impl::enqueueAndFlush(Session& s, const ChannelMessage& msg, ScopedFd attachedFd)
{
    if (!s.fd.valid()) return;
    std::string err;
    if (!s.writer.enqueue(msg, std::move(attachedFd), &err)) {
        closeSession(s.key, false, QString::fromStdString(err));
        return;
    }
    const FlushStatus st = s.writer.flush(s.fd.get(), &err);
    if (st == FlushStatus::Error) {
        closeSession(s.key, false, QString::fromStdString(err));
        return;
    }
    if (s.writeNotifier) s.writeNotifier->setEnabled(s.writer.hasPending());
}

void FormAChannelHost::Impl::sendRefusedAndClose(Session& s, const std::string& reason)
{
    const QString mod = s.moduleName;
    const QString inst = s.instanceId;
    const QString qReason = QString::fromStdString(reason);
    if (s.fd.valid()) {
        ChannelMessage ref;
        ref.kind = ChannelMsgKind::Refused;
        ref.reason = reason;
        if (s.writer.enqueue(ref)) (void)s.writer.flush(s.fd.get());
    }
    const QString key = s.key;
    closeSession(key, false, qReason);
    emit owner->viewRefused(mod, inst, qReason);
}

void FormAChannelHost::Impl::acceptOnGui(const QString& moduleName, const QString& instanceId, ScopedFd fd)
{
    if (!fd.valid() || moduleName.isEmpty() || instanceId.isEmpty()) return;
    if (!lcn::qt_host::setNonBlockingCloExec(fd.get())) return;

    const QString key = makeViewKey(moduleName, instanceId);
    if (sessions.find(key) != sessions.end()) {
        closeSession(key, false, QStringLiteral("replaced by newer channel"));
    }

    auto sess = std::make_unique<Session>();
    sess->key = key;
    sess->moduleName = moduleName;
    sess->instanceId = instanceId;
    sess->generation = nextGen++;
    sess->fd = std::move(fd);

    sess->readNotifier = std::make_unique<QSocketNotifier>(sess->fd.get(), QSocketNotifier::Read);
    QObject::connect(sess->readNotifier.get(), &QSocketNotifier::activated, owner, [this, key]() { onReadable(key); });

    sess->writeNotifier = std::make_unique<QSocketNotifier>(sess->fd.get(), QSocketNotifier::Write);
    sess->writeNotifier->setEnabled(false);
    QObject::connect(sess->writeNotifier.get(), &QSocketNotifier::activated, owner, [this, key]() { onWritable(key); });

    sess->helloTimer = std::make_unique<QTimer>();
    sess->helloTimer->setSingleShot(true);
    QObject::connect(sess->helloTimer.get(), &QTimer::timeout, owner, [this, key]() {
        auto it = sessions.find(key);
        if (it == sessions.end() || !it->second || it->second->state != State::AwaitHello) return;
        sendRefusedAndClose(*it->second, "handshake timed out");
    });
    sess->helloTimer->start(std::max(1, options.helloTimeoutMs));

    sessions.emplace(key, std::move(sess));
}

void FormAChannelHost::Impl::onReadable(const QString& key)
{
    for (;;) {
        auto it = sessions.find(key);
        if (it == sessions.end() || !it->second || !it->second->fd.valid()) return;
        Session& s = *it->second;

        ChannelMessage msg;
        std::string err;
        const RecvStatus st = s.reader.readNext(s.fd.get(), msg, &err);
        if (st == RecvStatus::Again) return;
        if (st == RecvStatus::Eof) {
            closeSession(key, false, QStringLiteral("peer closed channel"));
            return;
        }
        if (st == RecvStatus::Error) {
            closeSession(key, false, QString::fromStdString(err));
            return;
        }
        handleMessage(s, std::move(msg));
        // Re-check session presence because handleMessage may have closed it.
        if (sessions.find(key) == sessions.end()) return;
    }
}

void FormAChannelHost::Impl::onWritable(const QString& key)
{
    auto it = sessions.find(key);
    if (it == sessions.end() || !it->second || !it->second->fd.valid()) return;
    Session& s = *it->second;
    std::string err;
    const FlushStatus st = s.writer.flush(s.fd.get(), &err);
    if (st == FlushStatus::Error) {
        closeSession(key, false, QString::fromStdString(err));
        return;
    }
    if (s.writeNotifier) s.writeNotifier->setEnabled(s.writer.hasPending());
}

void FormAChannelHost::Impl::handleHello(Session& s, const ChannelMessage& msg)
{
    if (s.helloTimer) s.helloTimer->stop();

    const bool hasV1 = std::find(msg.versions.begin(), msg.versions.end(), lcn::qt_host::kFormAChannelVersion1)
        != msg.versions.end();
    if (!hasV1) {
        sendRefusedAndClose(s, "no common protocol version");
        return;
    }
    if (!compositor || !compositor->isRunning()) {
        sendRefusedAndClose(s, "compositor unavailable");
        return;
    }

    QString attachErr;
    ScopedFd waylandClientFd = compositor->attachClient(s.moduleName, s.instanceId, &attachErr);
    if (!waylandClientFd.valid()) {
        sendRefusedAndClose(s, attachErr.isEmpty() ? "failed to attach Wayland client" : attachErr.toStdString());
        return;
    }

    s.state = State::Open;

    ChannelMessage welcome;
    welcome.kind = ChannelMsgKind::Welcome;
    welcome.version = lcn::qt_host::kFormAChannelVersion1;
    enqueueAndFlush(s, welcome, std::move(waylandClientFd));
    if (sessions.find(s.key) == sessions.end()) return;

    // Push current active & density state immediately upon entering Open.
    ChannelMessage activeMsg;
    activeMsg.kind = ChannelMsgKind::Active;
    activeMsg.active = (s.key == activeKey);
    enqueueAndFlush(s, activeMsg);
    if (sessions.find(s.key) == sessions.end()) return;

    if (!density.isEmpty()) {
        ChannelMessage densityMsg;
        densityMsg.kind = ChannelMsgKind::Density;
        densityMsg.density = density.toStdString();
        enqueueAndFlush(s, densityMsg);
        if (sessions.find(s.key) == sessions.end()) return;
    }

    // Configure single-in-flight heartbeat timer [Q3-C7].
    const QString key = s.key;
    s.heartbeatTimer = std::make_unique<QTimer>();
    QObject::connect(s.heartbeatTimer.get(), &QTimer::timeout, owner, [this, key]() {
        auto it = sessions.find(key);
        if (it == sessions.end() || !it->second || it->second->state != State::Open) return;
        startHeartbeatPing(*it->second);
    });
    s.heartbeatTimer->start(std::max(5, options.heartbeatIntervalMs));

    s.pingDeadlineTimer = std::make_unique<QTimer>();
    s.pingDeadlineTimer->setSingleShot(true);
    QObject::connect(s.pingDeadlineTimer.get(), &QTimer::timeout, owner, [this, key]() {
        auto it = sessions.find(key);
        if (it == sessions.end() || !it->second || !it->second->pingInFlight) return;
        Session& sess = *it->second;
        if (!sess.reportedUnresponsive) {
            sess.reportedUnresponsive = true;
            emit owner->viewUnresponsive(sess.moduleName, sess.instanceId);
        }
    });

    emit owner->viewConnected(s.moduleName, s.instanceId);
}

void FormAChannelHost::Impl::startHeartbeatPing(Session& s)
{
    // At most ONE ping in flight per view [Q3-C7].
    if (s.pingInFlight) return;

    s.pingInFlight = true;
    s.pendingPingSeq = nextPingSeq++;
    s.pendingPingNonce = randomUint64();
    s.channelPongDone = false;
    s.pendingXdgSerial = compositor ? compositor->pingClient(s.moduleName, s.instanceId) : 0u;
    s.xdgPongDone = (s.pendingXdgSerial == 0u);

    ChannelMessage ping;
    ping.kind = ChannelMsgKind::Ping;
    ping.seq = s.pendingPingSeq;
    ping.nonce = s.pendingPingNonce;
    enqueueAndFlush(s, ping);
    if (sessions.find(s.key) == sessions.end()) return;

    if (s.pingDeadlineTimer) s.pingDeadlineTimer->start(std::max(5, options.heartbeatDeadlineMs));
}

void FormAChannelHost::Impl::maybeCompletePing(Session& s)
{
    if (!s.pingInFlight || !s.channelPongDone || !s.xdgPongDone) return;
    s.pingInFlight = false;
    s.pendingXdgSerial = 0;
    if (s.pingDeadlineTimer) s.pingDeadlineTimer->stop();
    if (s.reportedUnresponsive) {
        s.reportedUnresponsive = false;
        emit owner->viewResponsive(s.moduleName, s.instanceId);
    }
}

void FormAChannelHost::Impl::onXdgPong(const QString& moduleName, const QString& instanceId, std::uint32_t serial)
{
    const QString key = makeViewKey(moduleName, instanceId);
    auto it = sessions.find(key);
    if (it == sessions.end() || !it->second) return;
    Session& s = *it->second;
    if (s.pingInFlight && s.pendingXdgSerial != 0u && serial == s.pendingXdgSerial) {
        s.xdgPongDone = true;
        maybeCompletePing(s);
    }
}

void FormAChannelHost::Impl::handleMessage(Session& s, ChannelMessage msg)
{
    if (s.state == State::AwaitHello) {
        if (msg.kind != ChannelMsgKind::Hello) {
            sendRefusedAndClose(s, "expected hello before other messages");
            return;
        }
        handleHello(s, msg);
        return;
    }

    // State::Open
    switch (msg.kind) {
    case ChannelMsgKind::Hello:
        closeSession(s.key, false, QStringLiteral("unexpected duplicate hello"));
        return;

    case ChannelMsgKind::Pong:
        if (s.pingInFlight && msg.seq == s.pendingPingSeq && msg.nonce == s.pendingPingNonce) {
            s.channelPongDone = true;
            maybeCompletePing(s);
        }
        return;

    case ChannelMsgKind::Withdraw: {
        if (fileService) fileService->cancelViewOperations(s.key);
        if (compositor) compositor->detachClient(s.moduleName, s.instanceId);
        ChannelMessage ack;
        ack.kind = ChannelMsgKind::WithdrawAck;
        if (s.fd.valid() && s.writer.enqueue(ack)) (void)s.writer.flush(s.fd.get());
        closeSession(s.key, true, QStringLiteral("withdrawn"));
        return;
    }

    case ChannelMsgKind::PickReq: {
        if (!fileService) {
            ChannelMessage err;
            err.kind = ChannelMsgKind::PickErr;
            err.seq = msg.seq;
            err.code = "unavailable";
            err.message = "file service unavailable";
            enqueueAndFlush(s, err);
            return;
        }
        const QString key = s.key;
        const std::uint64_t gen = s.generation;
        QPointer<FormAChannelHost> weakOwner(owner);
        fileService->handlePickReq(key, s.moduleName, s.instanceId, msg,
            [this, weakOwner, key, gen](const ChannelMessage& reply, ScopedFd fd) {
                if (!weakOwner) return;
                auto it = sessions.find(key);
                if (it == sessions.end() || !it->second || it->second->generation != gen) return;
                enqueueAndFlush(*it->second, reply, std::move(fd));
            });
        return;
    }

    case ChannelMsgKind::PickClose:
        if (fileService) fileService->handlePickClose(s.key, msg.id);
        return;

    case ChannelMsgKind::SaveReq: {
        if (!fileService) {
            ChannelMessage err;
            err.kind = ChannelMsgKind::SaveErr;
            err.seq = msg.seq;
            err.code = "unavailable";
            err.message = "file service unavailable";
            enqueueAndFlush(s, err);
            return;
        }
        const QString key = s.key;
        const std::uint64_t gen = s.generation;
        QPointer<FormAChannelHost> weakOwner(owner);
        fileService->handleSaveReq(key, s.moduleName, s.instanceId, msg,
            [this, weakOwner, key, gen](const ChannelMessage& reply, ScopedFd fd) {
                if (!weakOwner) return;
                auto it = sessions.find(key);
                if (it == sessions.end() || !it->second || it->second->generation != gen) return;
                enqueueAndFlush(*it->second, reply, std::move(fd));
            });
        return;
    }

    case ChannelMsgKind::SaveDone: {
        if (!fileService) {
            ChannelMessage err;
            err.kind = ChannelMsgKind::SaveCommitErr;
            err.seq = msg.seq;
            err.id = msg.id;
            err.code = "unavailable";
            err.message = "file service unavailable";
            enqueueAndFlush(s, err);
            return;
        }
        const QString key = s.key;
        const std::uint64_t gen = s.generation;
        QPointer<FormAChannelHost> weakOwner(owner);
        fileService->handleSaveDone(key, msg, [this, weakOwner, key, gen](const ChannelMessage& reply, ScopedFd fd) {
            if (!weakOwner) return;
            auto it = sessions.find(key);
            if (it == sessions.end() || !it->second || it->second->generation != gen) return;
            enqueueAndFlush(*it->second, reply, std::move(fd));
        });
        return;
    }

    case ChannelMsgKind::SaveFailed:
        if (fileService) fileService->handleSaveFailed(s.key, msg.id);
        return;

    default:
        closeSession(s.key, false, QStringLiteral("unexpected message kind from view"));
        return;
    }
}

void FormAChannelHost::Impl::closeSession(const QString& key, bool withdrawn, const QString& reason)
{
    auto it = sessions.find(key);
    if (it == sessions.end()) return;
    std::unique_ptr<Session> s = std::move(it->second);
    sessions.erase(it);
    if (!s) return;

    if (s->helloTimer) s->helloTimer->stop();
    if (s->heartbeatTimer) s->heartbeatTimer->stop();
    if (s->pingDeadlineTimer) s->pingDeadlineTimer->stop();
    s->readNotifier.reset();
    s->writeNotifier.reset();
    s->writer.clear();
    s->fd.reset();

    if (fileService) fileService->cancelViewOperations(s->key);
    if (compositor) compositor->detachClient(s->moduleName, s->instanceId);

    if (withdrawn) {
        emit owner->viewWithdrawn(s->moduleName, s->instanceId);
    } else {
        emit owner->viewDisconnected(s->moduleName, s->instanceId, reason);
    }
}

FormAChannelHost::FormAChannelHost(
    FormACompositor* compositor, FormAFileService* fileService, FormAChannelHostOptions options, QObject* parent)
    : QObject(parent),
      d_(std::make_unique<Impl>())
{
    d_->owner = this;
    d_->compositor = compositor;
    d_->fileService = fileService;
    d_->options = options;

    if (compositor) {
        QObject::connect(compositor, &FormACompositor::xdgPongReceived, this,
            [this](
                const QString& mod, const QString& inst, std::uint32_t serial) { d_->onXdgPong(mod, inst, serial); });
    }
}

FormAChannelHost::~FormAChannelHost()
{
    while (!d_->sessions.empty()) {
        const QString key = d_->sessions.begin()->first;
        d_->closeSession(key, false, QStringLiteral("host shutting down"));
    }
}

void FormAChannelHost::acceptChannelFromMemberThread(
    const char* channelName, const char* peerModule, const char* peerInstanceId, int fd)
{
    if (fd < 0) return;
    auto ownedFd = std::make_shared<ScopedFd>(fd);
    if (!channelName || !peerModule || !peerInstanceId) return;
    if (std::strcmp(channelName, "surface") != 0) return;

    // [Q3-C3] Deep-copy borrowed strings synchronously before returning to liblcn_member chanThread.
    std::string modCopy(peerModule);
    std::string instCopy(peerInstanceId);
    QPointer<FormAChannelHost> weakSelf(this);

    QMetaObject::invokeMethod(
        this,
        [weakSelf, mod = std::move(modCopy), inst = std::move(instCopy), ownedFd = std::move(ownedFd)]() mutable {
            if (!weakSelf) return;
            weakSelf->acceptChannelOnGui(
                QString::fromStdString(mod), QString::fromStdString(inst), std::move(*ownedFd));
        },
        Qt::QueuedConnection);
}

void FormAChannelHost::acceptChannelOnGui(const QString& moduleName, const QString& instanceId, ScopedFd fd)
{
    d_->acceptOnGui(moduleName, instanceId, std::move(fd));
}

void FormAChannelHost::setActiveView(const QString& moduleName, const QString& instanceId)
{
    const QString newKey
        = (moduleName.isEmpty() || instanceId.isEmpty()) ? QString() : makeViewKey(moduleName, instanceId);
    if (newKey == d_->activeKey) return;

    const QString oldKey = d_->activeKey;
    d_->activeKey = newKey;
    if (d_->fileService) d_->fileService->setActiveView(newKey);

    if (!oldKey.isEmpty()) {
        auto it = d_->sessions.find(oldKey);
        if (it != d_->sessions.end() && it->second && it->second->state == Impl::State::Open) {
            ChannelMessage m;
            m.kind = ChannelMsgKind::Active;
            m.active = false;
            d_->enqueueAndFlush(*it->second, m);
        }
    }
    if (!newKey.isEmpty()) {
        auto it = d_->sessions.find(newKey);
        if (it != d_->sessions.end() && it->second && it->second->state == Impl::State::Open) {
            ChannelMessage m;
            m.kind = ChannelMsgKind::Active;
            m.active = true;
            d_->enqueueAndFlush(*it->second, m);
        }
    }
}

void FormAChannelHost::clearActiveView() { setActiveView(QString(), QString()); }

bool FormAChannelHost::setDensity(const QString& density)
{
    const std::string utf8 = density.toUtf8().toStdString();
    if (!lcn::qt_host::isValidDensity(utf8)) return false;
    d_->density = density;

    std::vector<QString> keys;
    keys.reserve(d_->sessions.size());
    for (const auto& [k, s] : d_->sessions) {
        if (s && s->state == Impl::State::Open) keys.push_back(k);
    }
    for (const QString& key : keys) {
        auto it = d_->sessions.find(key);
        if (it == d_->sessions.end() || !it->second) continue;
        ChannelMessage m;
        m.kind = ChannelMsgKind::Density;
        m.density = utf8;
        d_->enqueueAndFlush(*it->second, m);
    }
    return true;
}

void FormAChannelHost::closeViewChannel(const QString& moduleName, const QString& instanceId)
{
    d_->closeSession(makeViewKey(moduleName, instanceId), false, QStringLiteral("closed by embedder"));
}

bool FormAChannelHost::isViewOpen(const QString& moduleName, const QString& instanceId) const
{
    const auto it = d_->sessions.find(makeViewKey(moduleName, instanceId));
    return it != d_->sessions.end() && it->second && it->second->state == Impl::State::Open;
}

int FormAChannelHost::openViewCount() const
{
    int count = 0;
    for (const auto& [_, s] : d_->sessions) {
        if (s && s->state == Impl::State::Open) ++count;
    }
    return count;
}

}  // namespace lcn::qt::embed
