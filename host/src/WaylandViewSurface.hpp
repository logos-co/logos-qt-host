#pragma once
// WaylandViewSurface.hpp: Linux Form A view presenter using `QQuickRenderControl` (software
// `QQuickRenderTarget::fromPaintDevice`) + direct `libwayland-client` (`wl_display_connect_to_fd`)
// over the `SCM_RIGHTS` Wayland socket received in `welcome` [G1185, Q3-C1, Q3-C6].
//
// Always runs inside a `QT_QPA_PLATFORM=offscreen` `QGuiApplication`, so:
//   - views initialize and stay alive without any embedder (`PRESENTATION-PROFILE.md §2.4`);
//   - embedder disconnect tears down only this surface without exiting `QGuiApplication` (`§4`);
//   - zero Qt Widgets and zero `libqwayland.so` QPA plugin are loaded inside the sandboxed host.

#if defined(__linux__)

#include "ChannelWire.hpp"

#include <QEvent>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSize>

#include <cstdint>
#include <functional>
#include <memory>

class QQuickItem;
class QQuickRenderControl;
class QQuickWindow;
class QSocketNotifier;
class QTimer;

struct wl_buffer;
struct wl_callback;
struct wl_compositor;
struct wl_display;
struct wl_keyboard;
struct wl_output;
struct wl_pointer;
struct wl_registry;
struct wl_seat;
struct wl_shm;
struct wl_shm_pool;
struct wl_surface;
struct xdg_surface;
struct xdg_toplevel;
struct xdg_wm_base;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace lcn::qt_host {

class WaylandViewSurface final : public QObject {
    Q_OBJECT
public:
    using DisconnectedCallback = std::function<void()>;

    explicit WaylandViewSurface(QObject* parent = nullptr);
    ~WaylandViewSurface() override;

    // Connects to `waylandFd` (takes ownership), binds Wayland globals, creates ONE `xdg_toplevel`,
    // and parents `rootItem` into a software-rendered `QQuickWindow(&renderControl)`.
    // Does NOT call `show()` on the offscreen window [Q3-C4].
    bool attach(ScopedFd waylandFd, QQuickItem* rootItem, DisconnectedCallback onDisconnected);

    // Unparents `rootItem` BEFORE destroying `QQuickWindow` / `QQuickRenderControl` [Q3-C3] and
    // disconnects `wl_display`. Safe to call multiple times.
    void detach();

    bool isAttached() const noexcept { return display_ != nullptr; }

    // Internal Wayland listener trampolines (invoked strictly on Qt GUI thread).
    void handleGlobal(std::uint32_t name, const char* interface, std::uint32_t version);
    void handleWmBasePing(std::uint32_t serial);
    void handleXdgSurfaceConfigure(std::uint32_t serial);
    void handleXdgToplevelConfigure(std::int32_t width, std::int32_t height);
    void handleXdgToplevelClose();
    void handleSeatCapabilities(std::uint32_t caps);
    void handlePointerEnter(double x, double y);
    void handlePointerLeave();
    void handlePointerMotion(std::uint32_t time, double x, double y);
    void handlePointerButton(std::uint32_t time, std::uint32_t button, std::uint32_t state);
    void handlePointerAxis(std::uint32_t time, std::uint32_t axis, double value);
    void handleKeyboardKeymap(std::uint32_t format, int fd, std::uint32_t size);
    void handleKeyboardEnter();
    void handleKeyboardLeave();
    void handleKeyboardKey(std::uint32_t key, std::uint32_t state);
    void handleKeyboardModifiers(
        std::uint32_t modsDepressed, std::uint32_t modsLatched, std::uint32_t modsLocked, std::uint32_t group);
    void handleFrameDone();
    void handleBufferReleased(wl_buffer* buf);

private:
    struct ShmSlot {
        int fd = -1;
        void* data = nullptr;
        std::size_t byteSize = 0;
        int width = 0;
        int height = 0;
        wl_shm_pool* pool = nullptr;
        wl_buffer* buffer = nullptr;
        bool busy = false;
    };

    void onWaylandReadable();
    // Gives the window and its content item `configuredSize_`.
    void resizeWindow();
    // Hands Qt a mouse event at the pointer's position and time.
    void reportMouse(QEvent::Type type, Qt::MouseButton button);
    void scheduleRender();
    void renderFrame();
    ShmSlot* acquireShmSlot(int width, int height);
    void destroyShmSlot(ShmSlot& slot);
    void destroyAllShmSlots();
    void notifyDisconnected();

    DisconnectedCallback onDisconnected_;
    QPointer<QQuickItem> rootItem_;
    std::unique_ptr<QQuickRenderControl> renderControl_;
    std::unique_ptr<QQuickWindow> quickWindow_;
    std::unique_ptr<QSocketNotifier> wlNotifier_;
    std::unique_ptr<QTimer> renderTimer_;

    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_compositor* compositor_ = nullptr;
    wl_shm* shm_ = nullptr;
    wl_seat* seat_ = nullptr;
    wl_output* output_ = nullptr;
    wl_pointer* pointer_ = nullptr;
    wl_keyboard* keyboard_ = nullptr;
    xdg_wm_base* wmBase_ = nullptr;
    wl_surface* surface_ = nullptr;
    xdg_surface* xdgSurface_ = nullptr;
    xdg_toplevel* xdgToplevel_ = nullptr;
    wl_callback* frameCallback_ = nullptr;

    xkb_context* xkbCtx_ = nullptr;
    xkb_keymap* xkbKeymap_ = nullptr;
    xkb_state* xkbState_ = nullptr;

    static constexpr int kMaxShmSlots = 2;  // Strictly capped at 2 slots [Q3-C6]
    ShmSlot slots_[kMaxShmSlots]{};
    // Persistent CPU backing buffer for Qt Quick's software renderer: QSGSoftwareRenderer tracks
    // incremental dirty regions across frames assuming the paint device retains previous pixels.
    // Rendering into fresh transparent-wiped wl_shm slots drops all unchanged regions on frame 2+.
    QImage backingImage_;

    QSize configuredSize_{800, 600};
    QSize pendingSize_{0, 0};
    bool configured_ = false;
    bool renderPending_ = false;
    bool waitingFrameCallback_ = false;
    bool pointerInside_ = false;
    std::uint32_t pointerTime_ = 0;
    double pointerX_ = 0.0;
    double pointerY_ = 0.0;
    Qt::MouseButtons mouseButtons_ = Qt::NoButton;
    Qt::KeyboardModifiers keyMods_ = Qt::NoModifier;
    bool detaching_ = false;
};

}  // namespace lcn::qt_host

#endif  // defined(__linux__)
