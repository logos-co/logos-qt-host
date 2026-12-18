#pragma once
// FormBViewBridge.hpp: per-view QML context bridge (`_lcnViewHost`) for Form B shared Qt host
// (`active`, `density`, `surfaceAttached`, and §8 file pick/save matching `FormAViewHost`)
// [PRESENTATION-PROFILE.md §5, §6, §8; G1223, G1224, Q4-C5].

#include "ChannelWire.hpp"
#include "lcn/form_b_host.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVariantList>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace lcn::qt_host {

struct FormBViewBridgeCallbacks {
    std::function<bool(std::uint64_t seq, const std::string& title, const std::vector<FileFilter>& filters)> onPickReq;
    std::function<void(std::uint64_t pickId)> onPickClose;
    std::function<bool(std::uint64_t seq, const std::string& title, const std::string& suggestedName,
        const std::vector<FileFilter>& filters)>
        onSaveReq;
    std::function<bool(std::uint64_t seq, std::uint64_t saveId, std::uint64_t totalBytes)> onSaveDone;
    std::function<void(std::uint64_t saveId)> onSaveFailed;
};

// Runs strictly on the Qt GUI thread. Owned by `FormBSurfaceRegistry`'s `SurfaceRecord`.
// All completion signals (`pickCompleted`, `pickFailed`, `saveStarted`, `saveFailed`,
// `saveCommitted`, `saveCommitFailed`) are queued via `Qt::QueuedConnection` guarded by
// `QPointer<FormBViewBridge>` and `!isCut()` so `requestPickFile` / `requestSaveFile` /
// `finishSave` ALWAYS return `seq` before their completion signal fires [Q4-C5].
class FormBViewBridge final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ isActive NOTIFY activeChanged)
    Q_PROPERTY(QString density READ density NOTIFY densityChanged)
    Q_PROPERTY(bool surfaceAttached READ isSurfaceAttached NOTIFY surfaceAttachedChanged)

public:
    explicit FormBViewBridge(FormBViewBridgeCallbacks callbacks = {}, QObject* parent = nullptr);
    ~FormBViewBridge() override;

    void setCallbacks(FormBViewBridgeCallbacks callbacks);

    bool isActive() const noexcept { return active_; }
    QString density() const { return density_; }
    bool isSurfaceAttached() const noexcept { return surfaceAttached_; }
    bool isCut() const noexcept { return cut_; }

    void setActive(bool active);
    void setDensity(const QString& density);
    void setSurfaceAttached(bool attached);

    // Synchronous G1109 cut: marks bridge dead, closes all open picked-file fds and save pipes,
    // prevents any already-queued completion signals from firing, and emits `bridgeCut()` once.
    void cut();

    // Clears active save pipes when an embedder detaches without killing the view.
    void onEmbedderDetached();

    // Host/embedder reply delivery (GUI thread; fd ownership transferred via ScopedFd [Q4-C5]).
    void deliverPickReply(std::uint64_t seq, bool ok, std::uint64_t pickId, const std::string& name,
        std::uint64_t fileSize, ScopedFd fd, const std::string& errCode, const std::string& errMessage);
    void deliverSaveStartReply(std::uint64_t seq, bool ok, std::uint64_t saveId, const std::string& name,
        std::uint64_t maxBytes, ScopedFd pipeWr, const std::string& errCode, const std::string& errMessage);
    void deliverSaveCommitReply(
        std::uint64_t seq, std::uint64_t saveId, bool ok, const std::string& errCode, const std::string& errMessage);

    // QML / test-callable §8 file operations matching `FormAViewHost`.
    Q_INVOKABLE quint64 requestPickFile(const QString& title, const QVariantList& filters);
    Q_INVOKABLE QByteArray readPickedFile(quint64 id, qint64 offset, int maxBytes);
    Q_INVOKABLE void closePickedFile(quint64 id);

    Q_INVOKABLE quint64 requestSaveFile(
        const QString& title, const QString& suggestedName, const QVariantList& filters);
    Q_INVOKABLE qint64 writeSaveData(quint64 id, const QByteArray& bytes);
    Q_INVOKABLE quint64 finishSave(quint64 id, quint64 totalBytes);
    Q_INVOKABLE void abortSave(quint64 id);

    // Typed C++ file operations for `Logos.View 1.0` `HostServices` [B2-C1].
    bool readPickedFileExact(
        quint64 id, quint64 offset, quint32 maxBytes, std::vector<std::uint8_t>& out, std::string& err);
    bool writeSaveChunk(
        quint64 id, const std::uint8_t* data, std::size_t len, std::uint64_t& totalWrittenOut, std::string& err);

    std::size_t openPickCount() const noexcept { return openPicks_.size(); }
    std::size_t openSaveCount() const noexcept { return openSaves_.size(); }

signals:
    void activeChanged(bool active);
    void densityChanged(const QString& density);
    void surfaceAttachedChanged(bool attached);
    void bridgeCut();

    void pickCompleted(quint64 seq, quint64 id, const QString& name, quint64 size);
    void pickFailed(quint64 seq, const QString& code, const QString& message);
    void saveStarted(quint64 seq, quint64 id, const QString& name, quint64 maxBytes);
    void saveFailed(quint64 seq, const QString& code, const QString& message);
    void saveCommitted(quint64 seq, quint64 id);
    void saveCommitFailed(quint64 seq, quint64 id, const QString& code, const QString& message);

private:
    struct OpenPick {
        ScopedFd fd;
        std::uint64_t size = 0;
        std::string name;
    };

    struct OpenSave {
        ScopedFd pipeWr;
        std::uint64_t maxBytes = 0;
        std::uint64_t written = 0;
        std::string name;
    };

    void queuePickFailed(std::uint64_t seq, const QString& code, const QString& message);
    void queueSaveFailed(std::uint64_t seq, const QString& code, const QString& message);
    void queueSaveCommitFailed(std::uint64_t seq, std::uint64_t id, const QString& code, const QString& message);

    FormBViewBridgeCallbacks callbacks_;
    bool active_ = false;
    QString density_;
    bool surfaceAttached_ = false;
    bool cut_ = false;

    std::uint64_t nextSeq_ = 1;
    std::map<std::uint64_t, OpenPick> openPicks_;
    std::map<std::uint64_t, OpenSave> openSaves_;
};

}  // namespace lcn::qt_host
