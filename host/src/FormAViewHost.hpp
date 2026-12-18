#pragma once
// FormAViewHost.hpp: Linux Form A view-host channel client & view-side surface/file controller
// wired into `bin/lcn-qt-view-host` (`on_channel`, `on_mount`, `on_withdraw`)
// [PRESENTATION-PROFILE.md §4, §6, §8; G1185, G1186, G1188; Q3-C2, Q3-C3, Q3-C7].

#if defined(__linux__)

#include "ChannelWire.hpp"
#include "WaylandViewSurface.hpp"
#include "lcn/trusted_qt_host.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

class QQmlEngine;
class QQuickItem;
class QSocketNotifier;

namespace lcn::qt_host {

// View-side QML bridge exposed to the mounted view's engine as context property `_lcnFormAHost`
// (for Q5's view kit and Q3 E2E tests). Runs strictly on the Qt GUI thread.
class FormAViewHost final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ isActive NOTIFY activeChanged)
    Q_PROPERTY(QString density READ density NOTIFY densityChanged)
    Q_PROPERTY(bool surfaceAttached READ isSurfaceAttached NOTIFY surfaceAttachedChanged)
    Q_PROPERTY(QString refusedReason READ refusedReason NOTIFY refusedReasonChanged)

public:
    explicit FormAViewHost(QObject* parent = nullptr);
    ~FormAViewHost() override;

    // Thread-safe entry point invoked from `liblcn_member`'s `chanThread` [Q3-C3].
    // Deep-copies string pointers, wraps `fd` in `std::shared_ptr<ScopedFd>`, and dispatches
    // via `Qt::QueuedConnection` to the Qt GUI thread.
    void onChannelFromMemberThread(const char* channelName, const char* peerModule, const char* peerInstanceId, int fd);

    // Synchronous Qt GUI thread hooks registered on `QmlAdapter`.
    void onEngineSetup(const char* moduleName, QQmlEngine* engine);
    void onMount(const lcn_view_surface_info_t* info);
    void onWithdraw(const lcn_view_surface_info_t* info);

    bool isActive() const noexcept { return active_; }
    QString density() const { return density_; }
    bool isSurfaceAttached() const noexcept { return surface_ && surface_->isAttached(); }
    QString refusedReason() const { return refusedReason_; }

    // QML / test-callable §8 file operations over the Form A channel.
    Q_INVOKABLE quint64 requestPickFile(const QString& title, const QVariantList& filters);
    Q_INVOKABLE QByteArray readPickedFile(quint64 id, qint64 offset, int maxBytes);
    Q_INVOKABLE void closePickedFile(quint64 id);

    Q_INVOKABLE quint64 requestSaveFile(
        const QString& title, const QString& suggestedName, const QVariantList& filters);
    Q_INVOKABLE qint64 writeSaveData(quint64 id, const QByteArray& bytes);
    Q_INVOKABLE quint64 finishSave(quint64 id, quint64 totalBytes);
    Q_INVOKABLE void abortSave(quint64 id);

    // Typed C++ file operations for `Logos.View 1.0` `HostServices` (`SCM_RIGHTS` fds, max 8 open
    // read fds, zero QByteArray copy on sensitive save chunks) [B2-C1].
    bool readPickedFileExact(
        quint64 id, quint64 offset, quint32 maxBytes, std::vector<std::uint8_t>& out, std::string& err);
    bool writeSaveChunk(
        quint64 id, const std::uint8_t* data, std::size_t len, std::uint64_t& totalWrittenOut, std::string& err);

signals:
    void activeChanged(bool active);
    void densityChanged(const QString& density);
    void surfaceAttachedChanged(bool attached);
    void refusedReasonChanged(const QString& reason);
    void channelDropped();

    void pickCompleted(quint64 seq, quint64 id, const QString& name, quint64 size);
    void pickFailed(quint64 seq, const QString& code, const QString& message);
    void saveStarted(quint64 seq, quint64 id, const QString& name, quint64 maxBytes);
    void saveFailed(quint64 seq, const QString& code, const QString& message);
    void saveCommitted(quint64 seq, quint64 id);
    void saveCommitFailed(quint64 seq, quint64 id, const QString& code, const QString& message);

private:
    void handleChannelOnGui(const std::string& channelName, const std::string& peerModule,
        const std::string& peerInstanceId, const std::shared_ptr<ScopedFd>& fd);
    void onChannelReadable();
    void onChannelWritable();
    void handleMessage(ChannelMessage msg);
    void enqueueAndFlush(const ChannelMessage& msg);
    void dropChannelOnly();
    void closeAllFileHandles();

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

    bool mounted_ = false;
    std::uint64_t mountGen_ = 0;
    QPointer<QQuickItem> rootItem_;

    ScopedFd channelFd_;
    std::unique_ptr<QSocketNotifier> readNotifier_;
    std::unique_ptr<QSocketNotifier> writeNotifier_;
    ChannelStreamReader reader_{ChannelRole::View};
    ChannelStreamWriter writer_;
    bool welcomed_ = false;

    std::unique_ptr<WaylandViewSurface> surface_;

    bool active_ = false;
    QString density_;
    QString refusedReason_;

    std::uint64_t nextSeq_ = 1;
    std::map<std::uint64_t, OpenPick> openPicks_;
    std::map<std::uint64_t, OpenSave> openSaves_;
};

}  // namespace lcn::qt_host

#endif  // defined(__linux__)
