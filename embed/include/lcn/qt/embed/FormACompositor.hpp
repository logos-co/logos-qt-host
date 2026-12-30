#pragma once
// FormACompositor.hpp: Linux Form A socketless Wayland compositor & safe wl_shm surface widget
// [PRESENTATION-PROFILE.md §4, §7.1, §7.6, §9; G1185; Q3-C1, Q3-C4].
//
// Security invariants:
//   - Socketless: binds no named Wayland socket in XDG_RUNTIME_DIR or /tmp; every view connects
//     strictly via an anonymous socketpair passed to `wl_client_create`.
//   - Minimal globals: wl_display_set_global_filter exposes ONLY `wl_compositor`,
//     `wl_subcompositor`, `wl_shm`, `wl_seat`, `wl_output`, `xdg_wm_base` and `lcn_view_keyboard_v1`
//     (NO clipboard, NO drag-and-drop `wl_data_device_manager`, NO screencopy, NO dmabuf, NO private
//     Qt globals). Ours has events only [G1484].
//   - A view gets the keys of its own focus only, each with its text already worked out: no layout,
//     and no word of what was typed elsewhere [G1484].
//   - First-toplevel-only: unknown clients or any second `xdg_toplevel` from a mounted view receive
//     `sendClose()` immediately and are never mounted.
//   - Hostile `wl_shm` `ftruncate` `SIGBUS` immunity [Q3-C1]: every committed `wl_shm` buffer is
//     snapshotted into an embedder-owned heap `QImage` strictly inside `wl_shm_buffer_begin_access`
//     / `wl_shm_buffer_end_access`, and the client's `wl_buffer` is released immediately.
//   - Trusted-dialog focus revocation [Q3-C4]: automatically subscribes to `lcn-qt-host`'s single-
//     image `register_trusted_dialog_observer` hook (without linking `LcnQt::guard_widgets`) and
//     takes the keyboard from the views & blocks key forwarding while any trusted dialog is open.

#include "ChannelWire.hpp"
#include "lcn/trusted_qt_host.h"

#include <QImage>
#include <QObject>
#include <QString>

#include <cstdint>
#include <memory>

class QWaylandSeat;
class QWidget;
struct wl_display;

namespace lcn::qt::embed {

// Lives in the GUI thread, with its compositor and its widgets; every call and every slot too.
class FormACompositor final : public QObject {
    Q_OBJECT

public:
    explicit FormACompositor(const lcn_trusted_qt_host_v1_t* hostTable = nullptr, QObject* parent = nullptr);
    ~FormACompositor() override;

    FormACompositor(const FormACompositor&) = delete;
    FormACompositor& operator=(const FormACompositor&) = delete;

    // Starts the socketless QWaylandCompositor, QWaylandXdgShell, and 7-global filter. From here on this program's own
    // keys are safe from Qt's compositor too. It does not start if the program made another one before.
    bool start(QString* errOut = nullptr);
    bool isRunning() const noexcept;

    // Creates an anonymous AF_UNIX SOCK_STREAM socketpair, attaches the server end to `wl_display`
    // via `wl_client_create`, and returns the client fd to send via `welcome` + `SCM_RIGHTS`.
    lcn::qt_host::ScopedFd attachClient(
        const QString& moduleName, const QString& instanceId, QString* errOut = nullptr);

    // Detaches a view client. Its surface widget and its connection go later, by `deleteLater`, so it may be
    // called from a slot of this class or in an event of the widget.
    // Such a slot, or what the widget's events call, runs no event loop, not even a dialog's `exec()`, whether it
    // ends the view or not. The view's request may still be at work, and in the loop Qt's Wayland server would
    // destroy a view that has gone. Queue the call that opens the dialog.
    void detachClient(const QString& moduleName, const QString& instanceId);

    // Returns the QWidget displaying the mounted view surface (non-null once first toplevel arrives).
    QWidget* surfaceWidget(const QString& moduleName, const QString& instanceId) const;

    // Returns the last safely snapshotted QImage for the view (empty if no frame committed yet).
    QImage lastFrame(const QString& moduleName, const QString& instanceId) const;

    // Sends `xdg_wm_base.ping` to the view's Wayland client; returns ping serial (0 if unavailable).
    std::uint32_t pingClient(const QString& moduleName, const QString& instanceId);

    // Takes the keyboard from embedded views while a trusted dialog is open [§7.6, Q3-C4].
    void setTrustedDialogOpen(bool open);
    bool isTrustedDialogOpen() const noexcept;

    // Diagnostics & test accessors.
    wl_display* wlDisplay() const;
    QWaylandSeat* defaultSeat() const;
    int rejectedToplevelCount() const noexcept;
    int rejectedUnknownClientToplevelCount() const noexcept;
    int shmAccessCount() const noexcept;

    // Their slots run no event loop: see `detachClient`.
signals:
    void viewSurfaceMounted(const QString& moduleName, const QString& instanceId, QWidget* widget);
    void viewSurfaceUnmounted(const QString& moduleName, const QString& instanceId);
    void viewFrameUpdated(const QString& moduleName, const QString& instanceId);
    void xdgPongReceived(const QString& moduleName, const QString& instanceId, std::uint32_t serial);
    void extraToplevelRejected(const QString& moduleName, const QString& instanceId);
    void unknownClientToplevelRejected();

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace lcn::qt::embed
