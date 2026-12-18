#include "FormAHostServices.hpp"

#if defined(__linux__)

#include "../FormAViewHost.hpp"
#include "ViewContext.hpp"

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QVariantList>
#include <QVariantMap>

#include <map>

namespace lcn::qt_host::view {
namespace {

QString normalizeFormAErrorCode(const QString& raw)
{
    if (raw == QLatin1String("cancelled")) return QStringLiteral("CANCELLED");
    if (raw == QLatin1String("not-active")) return QStringLiteral("NOT_ACTIVE");
    if (raw == QLatin1String("busy")) return QStringLiteral("BUSY");
    if (raw == QLatin1String("bad-file")) return QStringLiteral("BAD_FILE");
    if (raw == QLatin1String("too-many-files")) return QStringLiteral("TOO_MANY_FILES");
    if (raw == QLatin1String("unavailable")) return QStringLiteral("UNAVAILABLE");
    if (raw == QLatin1String("invalid-request")) return QStringLiteral("INVALID_PARAMS");
    QString out = raw.toUpper();
    out.replace(QLatin1Char('-'), QLatin1Char('_'));
    return out.isEmpty() ? QStringLiteral("UNAVAILABLE") : out;
}

QVariantList toVariantFilters(const QList<HostFileFilter>& filters)
{
    QVariantList out;
    out.reserve(filters.size());
    for (const HostFileFilter& f : filters) {
        QVariantMap m;
        m.insert(QStringLiteral("name"), f.name);
        QVariantList pats;
        for (const QString& p : f.patterns) pats.append(p);
        m.insert(QStringLiteral("patterns"), pats);
        out.append(m);
    }
    return out;
}

class FormAHostServices final : public DefaultHostServices {
public:
    FormAHostServices(FormAViewHost* host, QQmlEngine* engine) : DefaultHostServices(engine), host_(host)
    {
        if (!host_) return;
        QObject::connect(host_, &FormAViewHost::activeChanged, &signalGuard_, [this](bool a) {
            if (viewCtx_) viewCtx_->setActive(a);
        });
        QObject::connect(host_, &FormAViewHost::densityChanged, &signalGuard_, [this](const QString& d) {
            if (viewCtx_) viewCtx_->setDensity(d);
        });
        QObject::connect(host_, &FormAViewHost::pickCompleted, &signalGuard_,
            [this](quint64 seq, quint64 id, const QString& name, quint64 size) {
                auto it = pendingPicks_.find(seq);
                if (it == pendingPicks_.end()) return;
                auto cb = std::move(it->second);
                pendingPicks_.erase(it);
                if (cb) cb(PickedFile{id, name, size}, {});
            });
        QObject::connect(host_, &FormAViewHost::pickFailed, &signalGuard_,
            [this](quint64 seq, const QString& code, const QString& message) {
                auto it = pendingPicks_.find(seq);
                if (it == pendingPicks_.end()) return;
                auto cb = std::move(it->second);
                pendingPicks_.erase(it);
                if (cb) cb(std::nullopt, HostError{normalizeFormAErrorCode(code), message});
            });
        QObject::connect(host_, &FormAViewHost::saveStarted, &signalGuard_,
            [this](quint64 seq, quint64 id, const QString& name, quint64 maxBytes) {
                auto it = pendingSaves_.find(seq);
                if (it == pendingSaves_.end()) return;
                auto cb = std::move(it->second);
                pendingSaves_.erase(it);
                if (cb) cb(SaveTargetInfo{id, name, maxBytes}, {});
            });
        QObject::connect(host_, &FormAViewHost::saveFailed, &signalGuard_,
            [this](quint64 seq, const QString& code, const QString& message) {
                auto it = pendingSaves_.find(seq);
                if (it == pendingSaves_.end()) return;
                auto cb = std::move(it->second);
                pendingSaves_.erase(it);
                if (cb) cb(std::nullopt, HostError{normalizeFormAErrorCode(code), message});
            });
        QObject::connect(host_, &FormAViewHost::saveCommitted, &signalGuard_, [this](quint64 seq, quint64 /*id*/) {
            auto it = pendingCommits_.find(seq);
            if (it == pendingCommits_.end()) return;
            auto cb = std::move(it->second);
            pendingCommits_.erase(it);
            if (cb) cb({});
        });
        QObject::connect(host_, &FormAViewHost::saveCommitFailed, &signalGuard_,
            [this](quint64 seq, quint64 /*id*/, const QString& code, const QString& message) {
                auto it = pendingCommits_.find(seq);
                if (it == pendingCommits_.end()) return;
                auto cb = std::move(it->second);
                pendingCommits_.erase(it);
                if (cb) cb(HostError{normalizeFormAErrorCode(code), message});
            });
        QObject::connect(host_, &FormAViewHost::channelDropped, &signalGuard_, [this]() { failAllPending(); });
    }

    ~FormAHostServices() override { failAllPending(); }

    void attachViewContext(ViewContext* viewCtx) override { viewCtx_ = viewCtx; }

    bool initialActive() const override { return host_ ? host_->isActive() : false; }
    QString initialDensity() const override { return host_ ? host_->density() : QString(); }

    void pickFile(const PickRequest& request, PickDone done) override
    {
        if (!host_) {
            if (done) done(std::nullopt, HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("no host")});
            return;
        }
        const QString title = request.title.isEmpty() ? QStringLiteral("Choose file") : request.title;
        const quint64 seq = host_->requestPickFile(title, toVariantFilters(request.filters));
        if (seq == 0u) {
            if (done) {
                done(std::nullopt,
                    HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("surface channel is not connected")});
            }
            return;
        }
        pendingPicks_.emplace(seq, std::move(done));
    }

    void saveFile(const SaveRequest& request, SaveDone done) override
    {
        if (!host_) {
            if (done) done(std::nullopt, HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("no host")});
            return;
        }
        const QString title = request.title.isEmpty() ? QStringLiteral("Save file") : request.title;
        const QString name = request.name.isEmpty() ? QStringLiteral("untitled") : request.name;
        const quint64 seq = host_->requestSaveFile(title, name, toVariantFilters(request.filters));
        if (seq == 0u) {
            if (done) {
                done(std::nullopt,
                    HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("surface channel is not connected")});
            }
            return;
        }
        pendingSaves_.emplace(seq, std::move(done));
    }

    void commitSave(std::uint64_t id, std::uint64_t totalBytes, CommitDone done) override
    {
        if (!host_) {
            if (done) done(HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("no host")});
            return;
        }
        const quint64 seq = host_->finishSave(id, totalBytes);
        if (seq == 0u) {
            if (done) {
                done(HostError{QStringLiteral("UNAVAILABLE"), QStringLiteral("save target or channel unavailable")});
            }
            return;
        }
        pendingCommits_.emplace(seq, std::move(done));
    }

    void abortSave(std::uint64_t id) override
    {
        if (host_) host_->abortSave(id);
    }

    void closeFile(std::uint64_t id) override
    {
        if (host_) host_->closePickedFile(id);
    }

    void readFile(std::uint64_t id, std::uint64_t offset, std::uint32_t length, FileReadDone done) override
    {
        FileReadResult r;
        if (!host_) {
            r.errorCode = "UNAVAILABLE";
            r.message = "no host";
        } else {
            std::string err;
            if (!host_->readPickedFileExact(id, offset, length, r.data, err)) {
                r.errorCode = "BAD_FILE";
                r.message = std::move(err);
            }
        }
        if (done) done(std::move(r));
    }

    void writeFile(
        std::uint64_t id, std::span<const std::uint8_t> data, bool /*sensitive*/, FileWriteDone done) override
    {
        FileWriteResult r;
        if (!host_) {
            r.errorCode = "UNAVAILABLE";
            r.message = "no host";
        } else {
            std::string err;
            std::uint64_t totalWritten = 0;
            if (!host_->writeSaveChunk(id, data.data(), data.size(), totalWritten, err)) {
                r.errorCode = "MODULE_ERROR";
                r.message = std::move(err);
            } else {
                r.hasWritten = true;
                r.written = totalWritten;
            }
        }
        if (done) done(std::move(r));
    }

private:
    void failAllPending()
    {
        const HostError err{QStringLiteral("UNAVAILABLE"), QStringLiteral("surface channel closed")};
        auto picks = std::move(pendingPicks_);
        pendingPicks_.clear();
        for (auto& [_, cb] : picks) {
            if (cb) cb(std::nullopt, err);
        }
        auto saves = std::move(pendingSaves_);
        pendingSaves_.clear();
        for (auto& [_, cb] : saves) {
            if (cb) cb(std::nullopt, err);
        }
        auto commits = std::move(pendingCommits_);
        pendingCommits_.clear();
        for (auto& [_, cb] : commits) {
            if (cb) cb(err);
        }
    }

    QPointer<FormAViewHost> host_;
    QPointer<ViewContext> viewCtx_;
    QObject signalGuard_;
    std::map<quint64, PickDone> pendingPicks_;
    std::map<quint64, SaveDone> pendingSaves_;
    std::map<quint64, CommitDone> pendingCommits_;
};

}  // namespace

std::unique_ptr<HostServices> createFormAHostServices(FormAViewHost* host, QQmlEngine* engine)
{
    return std::make_unique<FormAHostServices>(host, engine);
}

}  // namespace lcn::qt_host::view

#endif  // defined(__linux__)
