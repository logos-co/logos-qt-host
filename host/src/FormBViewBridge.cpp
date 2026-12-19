#include "FormBViewBridge.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QVariantMap>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace lcn::qt_host {
namespace {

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

FormBViewBridge::FormBViewBridge(FormBViewBridgeCallbacks callbacks, QObject* parent)
    : QObject(parent),
      callbacks_(std::move(callbacks))
{
}

FormBViewBridge::~FormBViewBridge()
{
    openPicks_.clear();
    openSaves_.clear();
}

void FormBViewBridge::setCallbacks(FormBViewBridgeCallbacks callbacks) { callbacks_ = std::move(callbacks); }

void FormBViewBridge::setActive(bool active)
{
    if (cut_ || active_ == active) return;
    active_ = active;
    emit activeChanged(active_);
}

void FormBViewBridge::setDensity(const QString& density)
{
    if (cut_ || density_ == density) return;
    density_ = density;
    emit densityChanged(density_);
}

void FormBViewBridge::setSurfaceAttached(bool attached)
{
    if (cut_ || surfaceAttached_ == attached) return;
    surfaceAttached_ = attached;
    emit surfaceAttachedChanged(surfaceAttached_);
}

void FormBViewBridge::cut()
{
    if (cut_) return;
    cut_ = true;
    callbacks_ = {};
    openPicks_.clear();
    openSaves_.clear();
    active_ = false;
    surfaceAttached_ = false;
    emit bridgeCut();
}

void FormBViewBridge::onEmbedderDetached()
{
    if (cut_) return;
    openSaves_.clear();
    if (surfaceAttached_) {
        surfaceAttached_ = false;
        emit surfaceAttachedChanged(false);
    }
    if (active_) {
        active_ = false;
        emit activeChanged(false);
    }
    emit bridgeCut();
}

void FormBViewBridge::queuePickFailed(std::uint64_t seq, const QString& code, const QString& message)
{
    QPointer<FormBViewBridge> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, seq, code, message]() {
            if (!self || self->isCut()) return;
            emit self->pickFailed(seq, code, message);
        },
        Qt::QueuedConnection);
}

void FormBViewBridge::queueSaveFailed(std::uint64_t seq, const QString& code, const QString& message)
{
    QPointer<FormBViewBridge> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, seq, code, message]() {
            if (!self || self->isCut()) return;
            emit self->saveFailed(seq, code, message);
        },
        Qt::QueuedConnection);
}

void FormBViewBridge::queueSaveCommitFailed(
    std::uint64_t seq, std::uint64_t id, const QString& code, const QString& message)
{
    QPointer<FormBViewBridge> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, seq, id, code, message]() {
            if (!self || self->isCut()) return;
            emit self->saveCommitFailed(seq, id, code, message);
        },
        Qt::QueuedConnection);
}

void FormBViewBridge::deliverPickReply(std::uint64_t seq, bool ok, std::uint64_t pickId, const std::string& name,
    std::uint64_t fileSize, ScopedFd fd, const std::string& errCode, const std::string& errMessage)
{
    if (cut_) return;
    if (!ok) {
        queuePickFailed(seq, errCode.empty() ? QStringLiteral("unavailable") : QString::fromStdString(errCode),
            QString::fromStdString(errMessage));
        return;
    }
    if (!fd.valid() || openPicks_.size() >= kFormAMaxOpenPickFds || openPicks_.count(pickId) != 0u) {
        // [Q4-C5] ScopedFd closes `fd` cleanly on scope exit.
        const bool tooMany = openPicks_.size() >= kFormAMaxOpenPickFds;
        queuePickFailed(seq, tooMany ? QStringLiteral("too-many-files") : QStringLiteral("bad-file"),
            tooMany ? QStringLiteral("too many open picked files") : QStringLiteral("invalid picked file handle"));
        return;
    }
    OpenPick op;
    op.fd = std::move(fd);
    op.size = fileSize;
    op.name = name;
    openPicks_.emplace(pickId, std::move(op));

    QPointer<FormBViewBridge> self(this);
    const QString qName = QString::fromStdString(name);
    QMetaObject::invokeMethod(
        this,
        [self, seq, pickId, qName, fileSize]() {
            if (!self || self->isCut()) return;
            emit self->pickCompleted(seq, pickId, qName, fileSize);
        },
        Qt::QueuedConnection);
}

void FormBViewBridge::deliverSaveStartReply(std::uint64_t seq, bool ok, std::uint64_t saveId, const std::string& name,
    std::uint64_t maxBytes, ScopedFd pipeWr, const std::string& errCode, const std::string& errMessage)
{
    if (cut_) return;
    if (!ok) {
        queueSaveFailed(seq, errCode.empty() ? QStringLiteral("unavailable") : QString::fromStdString(errCode),
            QString::fromStdString(errMessage));
        return;
    }
    if (!pipeWr.valid() || openSaves_.count(saveId) != 0u) {
        queueSaveFailed(seq, QStringLiteral("bad-file"), QStringLiteral("invalid save target handle"));
        return;
    }
    OpenSave os;
    os.pipeWr = std::move(pipeWr);
    os.maxBytes = maxBytes;
    os.name = name;
    openSaves_.emplace(saveId, std::move(os));

    QPointer<FormBViewBridge> self(this);
    const QString qName = QString::fromStdString(name);
    QMetaObject::invokeMethod(
        this,
        [self, seq, saveId, qName, maxBytes]() {
            if (!self || self->isCut()) return;
            emit self->saveStarted(seq, saveId, qName, maxBytes);
        },
        Qt::QueuedConnection);
}

void FormBViewBridge::deliverSaveCommitReply(
    std::uint64_t seq, std::uint64_t saveId, bool ok, const std::string& errCode, const std::string& errMessage)
{
    openSaves_.erase(saveId);
    if (cut_) return;
    if (!ok) {
        queueSaveCommitFailed(seq, saveId,
            errCode.empty() ? QStringLiteral("io-error") : QString::fromStdString(errCode),
            QString::fromStdString(errMessage));
        return;
    }
    QPointer<FormBViewBridge> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, seq, saveId]() {
            if (!self || self->isCut()) return;
            emit self->saveCommitted(seq, saveId);
        },
        Qt::QueuedConnection);
}

quint64 FormBViewBridge::requestPickFile(const QString& title, const QVariantList& filters)
{
    if (cut_) return 0;
    const std::uint64_t seq = nextSeq_++;
    if (!callbacks_.onPickReq || !callbacks_.onPickReq(seq, title.toStdString(), parseFilterList(filters))) {
        queuePickFailed(seq, QStringLiteral("unavailable"), QStringLiteral("no active Form B embedder"));
    }
    return seq;
}

QByteArray FormBViewBridge::readPickedFile(quint64 id, qint64 offset, int maxBytes)
{
    // [P6-C4] Enforce GUI-thread affinity so per-pickId handle reads are serialized (critical on
    // Windows where ReadFile(..., &ov) on a synchronous handle updates the shared file pointer).
    const QCoreApplication* app = QCoreApplication::instance();
    if (app != nullptr && QThread::currentThread() != app->thread()) return {};
    if (cut_ || offset < 0 || maxBytes <= 0) return {};
    const auto it = openPicks_.find(id);
    if (it == openPicks_.end() || !it->second.fd.valid()) return {};
    const int capped = std::min(maxBytes, 1024 * 1024);
    QByteArray buf(capped, Qt::Uninitialized);
#if defined(_WIN32)
    const intptr_t rawH = ::_get_osfhandle(it->second.fd.get());
    if (rawH == -1) return {};
    HANDLE h = reinterpret_cast<HANDLE>(rawH);
    OVERLAPPED ov{};
    const auto uoff = static_cast<std::uint64_t>(offset);
    ov.Offset = static_cast<DWORD>(uoff & 0xFFFFFFFFu);
    ov.OffsetHigh = static_cast<DWORD>((uoff >> 32u) & 0xFFFFFFFFu);
    DWORD got = 0;
    const DWORD want = static_cast<DWORD>(std::min<std::uint64_t>(
        static_cast<std::uint64_t>(capped), static_cast<std::uint64_t>(std::numeric_limits<DWORD>::max())));
    if (!::ReadFile(h, buf.data(), want, &got, &ov)) {
        if (::GetLastError() == ERROR_HANDLE_EOF) return {};
        return {};
    }
    if (got == 0) return {};
    buf.resize(static_cast<qsizetype>(got));
    return buf;
#else
    ssize_t n = 0;
    do {
        n = ::pread(it->second.fd.get(), buf.data(), static_cast<std::size_t>(capped), static_cast<off_t>(offset));
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return {};
    buf.resize(static_cast<qsizetype>(n));
    return buf;
#endif
}

void FormBViewBridge::closePickedFile(quint64 id)
{
    if (openPicks_.erase(id) == 0u) return;
    if (!cut_ && callbacks_.onPickClose) {
        callbacks_.onPickClose(id);
    }
}

quint64 FormBViewBridge::requestSaveFile(
    const QString& title, const QString& suggestedName, const QVariantList& filters)
{
    if (cut_) return 0;
    const std::uint64_t seq = nextSeq_++;
    if (!callbacks_.onSaveReq
        || !callbacks_.onSaveReq(seq, title.toStdString(), suggestedName.toStdString(), parseFilterList(filters))) {
        queueSaveFailed(seq, QStringLiteral("unavailable"), QStringLiteral("no active Form B embedder"));
    }
    return seq;
}

qint64 FormBViewBridge::writeSaveData(quint64 id, const QByteArray& bytes)
{
    if (cut_) return -1;
    const auto it = openSaves_.find(id);
    if (it == openSaves_.end() || !it->second.pipeWr.valid()) return -1;
    const char* ptr = bytes.constData();
    std::size_t rem = static_cast<std::size_t>(bytes.size());
    std::size_t total = 0;
    while (rem > 0u) {
#if defined(_WIN32)
        const intptr_t rawH = ::_get_osfhandle(it->second.pipeWr.get());
        if (rawH == -1) return -1;
        DWORD wrote = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(rem, static_cast<std::size_t>(1024u * 1024u)));
        if (!::WriteFile(reinterpret_cast<HANDLE>(rawH), ptr + total, chunk, &wrote, nullptr) || wrote == 0) {
            return -1;
        }
        total += static_cast<std::size_t>(wrote);
        rem -= static_cast<std::size_t>(wrote);
#else
        ssize_t n = 0;
        do {
            n = ::write(it->second.pipeWr.get(), ptr + total, rem);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) return -1;
        total += static_cast<std::size_t>(n);
        rem -= static_cast<std::size_t>(n);
#endif
    }
    it->second.written += total;
    return static_cast<qint64>(total);
}

quint64 FormBViewBridge::finishSave(quint64 id, quint64 totalBytes)
{
    if (cut_) return 0;
    const auto it = openSaves_.find(id);
    if (it == openSaves_.end()) return 0;
    it->second.pipeWr.reset();  // Close write end cleanly so embedder reaches EOF!
    const std::uint64_t seq = nextSeq_++;
    if (!callbacks_.onSaveDone || !callbacks_.onSaveDone(seq, id, totalBytes)) {
        openSaves_.erase(it);
        queueSaveCommitFailed(seq, id, QStringLiteral("unavailable"), QStringLiteral("no active Form B embedder"));
    }
    return seq;
}

void FormBViewBridge::abortSave(quint64 id)
{
    if (openSaves_.erase(id) == 0u) return;
    if (!cut_ && callbacks_.onSaveFailed) {
        callbacks_.onSaveFailed(id);
    }
}

bool FormBViewBridge::readPickedFileExact(
    quint64 id, quint64 offset, quint32 maxBytes, std::vector<std::uint8_t>& out, std::string& err)
{
    out.clear();
    const QCoreApplication* app = QCoreApplication::instance();
    if (app != nullptr && QThread::currentThread() != app->thread()) {
        err = "readPickedFileExact must be called on the Qt GUI thread";
        return false;
    }
    if (cut_) {
        err = "view bridge is closed";
        return false;
    }
    if (maxBytes == 0u) {
        err = "read length must be positive";
        return false;
    }
    const std::size_t capped = std::min<std::size_t>(maxBytes, std::size_t{1024u} * 1024u);
#if defined(_WIN32)
    const auto maxOff = static_cast<quint64>(std::numeric_limits<std::int64_t>::max());
#else
    const auto maxOff = static_cast<quint64>(std::numeric_limits<off_t>::max());
#endif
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
#if defined(_WIN32)
    const intptr_t rawH = ::_get_osfhandle(it->second.fd.get());
    if (rawH == -1) {
        out.clear();
        err = "invalid Win32 file handle";
        return false;
    }
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = static_cast<DWORD>((offset >> 32u) & 0xFFFFFFFFu);
    DWORD got = 0;
    const DWORD want = static_cast<DWORD>(capped);
    if (!::ReadFile(reinterpret_cast<HANDLE>(rawH), out.data(), want, &got, &ov)) {
        const DWORD e = ::GetLastError();
        if (e == ERROR_HANDLE_EOF) {
            out.clear();
            return true;
        }
        out.clear();
        err = "ReadFile failed with win32 error " + std::to_string(static_cast<unsigned long>(e));
        return false;
    }
    out.resize(static_cast<std::size_t>(got));
    return true;
#else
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
#endif
}

bool FormBViewBridge::writeSaveChunk(
    quint64 id, const std::uint8_t* data, std::size_t len, std::uint64_t& totalWrittenOut, std::string& err)
{
    if (cut_) {
        err = "view bridge is closed";
        return false;
    }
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
#if defined(_WIN32)
        const intptr_t rawH = ::_get_osfhandle(it->second.pipeWr.get());
        if (rawH == -1) {
            err = "invalid Win32 save pipe handle";
            return false;
        }
        DWORD wrote = 0;
        const DWORD chunk
            = static_cast<DWORD>(std::min<std::size_t>(len - total, static_cast<std::size_t>(1024u * 1024u)));
        if (!::WriteFile(reinterpret_cast<HANDLE>(rawH), data + total, chunk, &wrote, nullptr) || wrote == 0) {
            err = "save pipe write failed";
            return false;
        }
        total += static_cast<std::size_t>(wrote);
#else
        ssize_t n = 0;
        do {
            n = ::write(it->second.pipeWr.get(), data + total, len - total);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) {
            err = std::string("save pipe write failed: ") + (n < 0 ? std::strerror(errno) : "closed");
            return false;
        }
        total += static_cast<std::size_t>(n);
#endif
    }
    it->second.written += total;
    totalWrittenOut = it->second.written;
    return true;
}

}  // namespace lcn::qt_host
