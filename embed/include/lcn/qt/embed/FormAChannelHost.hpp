#pragma once
// FormAChannelHost.hpp: Linux Form A embedder-side control channel host (`qt-host.presentation.1`)
// [PRESENTATION-PROFILE.md §4, §6, §8; G1186; Q3-C2, Q3-C3, Q3-C7].
//
// Responsibilities:
//   - Thread-safe `acceptChannelFromMemberThread` entry point for C2 `on_channel` delivery
//     (deep-copies borrowed `const char*` strings, wraps `fd` in `std::shared_ptr<ScopedFd>`,
//     dispatches via `Qt::QueuedConnection` to the Qt GUI thread [Q3-C3]).
//   - Strict `AwaitHello` -> `Open` state machine with 10 s handshake timeout (configurable in tests).
//   - Zero-fd enforcement on all incoming frames (`ChannelRole::Embedder` [Q3-C2]).
//   - Single in-flight 2 s heartbeat (`ping` + `xdg_wm_base.ping`) emitting `viewUnresponsive`
//     once per episode (and `viewResponsive` if a late pong arrives) without ever killing the view.
//   - Routing of `active`, `density`, `withdraw` -> `withdraw_ack`, and §8 file pick/save messages.

#include "ChannelWire.hpp"
#include "lcn/qt/embed/FormACompositor.hpp"
#include "lcn/qt/embed/FormAFileService.hpp"

#include <QObject>
#include <QString>

#include <cstdint>
#include <memory>

namespace lcn::qt::embed {

struct FormAChannelHostOptions {
    int helloTimeoutMs = 10000;     // Normative 10 s handshake timeout [PRESENTATION-PROFILE.md §4]
    int heartbeatIntervalMs = 2000; // Normative 2 s heartbeat interval
    int heartbeatDeadlineMs = 2000; // Normative 2 s pong deadline
};

class FormAChannelHost final : public QObject {
    Q_OBJECT

public:
    FormAChannelHost(FormACompositor* compositor, FormAFileService* fileService, FormAChannelHostOptions options = {},
        QObject* parent = nullptr);
    ~FormAChannelHost() override;

    FormAChannelHost(const FormAChannelHost&) = delete;
    FormAChannelHost& operator=(const FormAChannelHost&) = delete;

  // Thread-safe entry point invoked from `liblcn_member`'s `chanThread` [Q3-C3, Q3-C7].
  // Only accepts `channelName == "surface"`; closes `fd` if invalid or wrong channel name.
    void acceptChannelFromMemberThread(
        const char* channelName, const char* peerModule, const char* peerInstanceId, int fd);

  // Direct Qt GUI thread entry point (for unit/E2E tests).
    void acceptChannelOnGui(const QString& moduleName, const QString& instanceId, lcn::qt_host::ScopedFd fd);

  // Embedder state controls.
    void setActiveView(const QString& moduleName, const QString& instanceId);
    void clearActiveView();
    bool setDensity(const QString& density);

  // Closes a specific view channel cleanly (e.g. on embedder-side view close).
    void closeViewChannel(const QString& moduleName, const QString& instanceId);

    bool isViewOpen(const QString& moduleName, const QString& instanceId) const;
    int openViewCount() const;

signals:
    void viewConnected(const QString& moduleName, const QString& instanceId);
    void viewRefused(const QString& moduleName, const QString& instanceId, const QString& reason);
    void viewWithdrawn(const QString& moduleName, const QString& instanceId);
    void viewDisconnected(const QString& moduleName, const QString& instanceId, const QString& reason);
    void viewUnresponsive(const QString& moduleName, const QString& instanceId);
    void viewResponsive(const QString& moduleName, const QString& instanceId);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace lcn::qt::embed
