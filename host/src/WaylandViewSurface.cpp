#include "WaylandViewSurface.hpp"

#if defined(__linux__)

#include "xdg-shell-client-protocol.h"

#include <lcn/qt/ViewWindows.h>

#include <QCoreApplication>
#include <QCursor>
#include <QFocusEvent>
#include <QImage>
#include <QKeyEvent>
#include <QPointF>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QSocketNotifier>
#include <QTimer>
#include <private/qhighdpiscaling_p.h>
#include <qpa/qwindowsysteminterface.h>

#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace lcn::qt_host {
namespace {

inline constexpr int kMinDim = 1;
inline constexpr int kMaxDim = 4096;  // [Q3-C6] <= 64 MiB per ARGB32 slot
inline constexpr int kDefaultWidth = 800;
inline constexpr int kDefaultHeight = 600;
inline constexpr std::size_t kMaxKeymapBytes = std::size_t{4} * 1024u * 1024u;

int clampDim(int v) { return std::max(kMinDim, std::min(kMaxDim, v)); }

// The compositor's clock counts whole milliseconds, and starts again after 49 days. It is less than a second behind
// only when the time here went ahead of it.
std::uint32_t notBefore(std::uint32_t least, std::uint32_t time) { return least - time < 1000u ? least : time; }

Qt::MouseButton linuxBtnToQt(std::uint32_t btn)
{
    switch (btn) {
    case BTN_LEFT:
        return Qt::LeftButton;
    case BTN_RIGHT:
        return Qt::RightButton;
    case BTN_MIDDLE:
        return Qt::MiddleButton;
    default:
        return Qt::NoButton;
    }
}

int xkbSymToQtKey(xkb_keysym_t sym)
{
    if (sym >= XKB_KEY_a && sym <= XKB_KEY_z) {
        return Qt::Key_A + static_cast<int>(sym - XKB_KEY_a);
    }
    if (sym >= XKB_KEY_A && sym <= XKB_KEY_Z) {
        return Qt::Key_A + static_cast<int>(sym - XKB_KEY_A);
    }
    if (sym >= XKB_KEY_0 && sym <= XKB_KEY_9) {
        return Qt::Key_0 + static_cast<int>(sym - XKB_KEY_0);
    }
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        return Qt::Key_Return;
    case XKB_KEY_Escape:
        return Qt::Key_Escape;
    case XKB_KEY_Tab:
        return Qt::Key_Tab;
    case XKB_KEY_ISO_Left_Tab:
        return Qt::Key_Backtab;
    case XKB_KEY_BackSpace:
        return Qt::Key_Backspace;
    case XKB_KEY_Delete:
        return Qt::Key_Delete;
    case XKB_KEY_Left:
        return Qt::Key_Left;
    case XKB_KEY_Right:
        return Qt::Key_Right;
    case XKB_KEY_Up:
        return Qt::Key_Up;
    case XKB_KEY_Down:
        return Qt::Key_Down;
    case XKB_KEY_Home:
        return Qt::Key_Home;
    case XKB_KEY_End:
        return Qt::Key_End;
    case XKB_KEY_space:
        return Qt::Key_Space;
    case XKB_KEY_Shift_L:
    case XKB_KEY_Shift_R:
        return Qt::Key_Shift;
    case XKB_KEY_Control_L:
    case XKB_KEY_Control_R:
        return Qt::Key_Control;
    case XKB_KEY_Alt_L:
    case XKB_KEY_Alt_R:
        return Qt::Key_Alt;
    case XKB_KEY_Super_L:
    case XKB_KEY_Super_R:
        return Qt::Key_Meta;
    default:
        if (sym >= 0x20u && sym <= 0x7Eu) {
            return static_cast<int>(sym);
        }
        return Qt::Key_unknown;
    }
}

void registryGlobal(void* data, wl_registry*, std::uint32_t name, const char* iface, std::uint32_t ver)
{
    static_cast<WaylandViewSurface*>(data)->handleGlobal(name, iface, ver);
}

void registryGlobalRemove(void*, wl_registry*, std::uint32_t) {}

const wl_registry_listener kRegistryListener = {
    &registryGlobal,
    &registryGlobalRemove,
};

void wmBasePing(void* data, xdg_wm_base*, std::uint32_t serial)
{
    static_cast<WaylandViewSurface*>(data)->handleWmBasePing(serial);
}

const xdg_wm_base_listener kWmBaseListener = {
    &wmBasePing,
};

void xdgSurfaceConfigure(void* data, xdg_surface*, std::uint32_t serial)
{
    static_cast<WaylandViewSurface*>(data)->handleXdgSurfaceConfigure(serial);
}

const xdg_surface_listener kXdgSurfaceListener = {
    &xdgSurfaceConfigure,
};

void xdgToplevelConfigure(void* data, xdg_toplevel*, std::int32_t w, std::int32_t h, wl_array*)
{
    static_cast<WaylandViewSurface*>(data)->handleXdgToplevelConfigure(w, h);
}

void xdgToplevelClose(void* data, xdg_toplevel*) { static_cast<WaylandViewSurface*>(data)->handleXdgToplevelClose(); }

const xdg_toplevel_listener kXdgToplevelListener = []() {
    xdg_toplevel_listener l{};
    l.configure = &xdgToplevelConfigure;
    l.close = &xdgToplevelClose;
    return l;
}();

void seatCapabilities(void* data, wl_seat*, std::uint32_t caps)
{
    static_cast<WaylandViewSurface*>(data)->handleSeatCapabilities(caps);
}

void seatName(void*, wl_seat*, const char*) {}

const wl_seat_listener kSeatListener = {
    &seatCapabilities,
    &seatName,
};

void pointerEnter(void* data, wl_pointer*, std::uint32_t, wl_surface*, wl_fixed_t sx, wl_fixed_t sy)
{
    static_cast<WaylandViewSurface*>(data)->handlePointerEnter(wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}

void pointerLeave(void* data, wl_pointer*, std::uint32_t, wl_surface*)
{
    static_cast<WaylandViewSurface*>(data)->handlePointerLeave();
}

void pointerMotion(void* data, wl_pointer*, std::uint32_t time, wl_fixed_t sx, wl_fixed_t sy)
{
    static_cast<WaylandViewSurface*>(data)->handlePointerMotion(time, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}

void pointerButton(void* data, wl_pointer*, std::uint32_t, std::uint32_t time, std::uint32_t btn, std::uint32_t state)
{
    static_cast<WaylandViewSurface*>(data)->handlePointerButton(time, btn, state);
}

void pointerAxis(void* data, wl_pointer*, std::uint32_t time, std::uint32_t axis, wl_fixed_t val)
{
    static_cast<WaylandViewSurface*>(data)->handlePointerAxis(time, axis, wl_fixed_to_double(val));
}

void pointerFrame(void*, wl_pointer*) {}
void pointerAxisSource(void*, wl_pointer*, std::uint32_t) {}
void pointerAxisStop(void*, wl_pointer*, std::uint32_t, std::uint32_t) {}
void pointerAxisDiscrete(void*, wl_pointer*, std::uint32_t, std::int32_t) {}

const wl_pointer_listener kPointerListener = []() {
    wl_pointer_listener l{};
    l.enter = &pointerEnter;
    l.leave = &pointerLeave;
    l.motion = &pointerMotion;
    l.button = &pointerButton;
    l.axis = &pointerAxis;
    l.frame = &pointerFrame;
    l.axis_source = &pointerAxisSource;
    l.axis_stop = &pointerAxisStop;
    l.axis_discrete = &pointerAxisDiscrete;
    return l;
}();

void keyboardKeymap(void* data, wl_keyboard*, std::uint32_t format, int fd, std::uint32_t size)
{
    static_cast<WaylandViewSurface*>(data)->handleKeyboardKeymap(format, fd, size);
}

void keyboardEnter(void* data, wl_keyboard*, std::uint32_t, wl_surface*, wl_array*)
{
    static_cast<WaylandViewSurface*>(data)->handleKeyboardEnter();
}

void keyboardLeave(void* data, wl_keyboard*, std::uint32_t, wl_surface*)
{
    static_cast<WaylandViewSurface*>(data)->handleKeyboardLeave();
}

void keyboardKey(void* data, wl_keyboard*, std::uint32_t, std::uint32_t, std::uint32_t key, std::uint32_t state)
{
    static_cast<WaylandViewSurface*>(data)->handleKeyboardKey(key, state);
}

void keyboardModifiers(
    void* data, wl_keyboard*, std::uint32_t, std::uint32_t dep, std::uint32_t lat, std::uint32_t loc, std::uint32_t grp)
{
    static_cast<WaylandViewSurface*>(data)->handleKeyboardModifiers(dep, lat, loc, grp);
}

void keyboardRepeatInfo(void*, wl_keyboard*, std::int32_t, std::int32_t) {}

const wl_keyboard_listener kKeyboardListener = {
    &keyboardKeymap,
    &keyboardEnter,
    &keyboardLeave,
    &keyboardKey,
    &keyboardModifiers,
    &keyboardRepeatInfo,
};

void frameCallbackDone(void* data, wl_callback*, std::uint32_t)
{
    static_cast<WaylandViewSurface*>(data)->handleFrameDone();
}

const wl_callback_listener kFrameListener = {
    &frameCallbackDone,
};

void bufferRelease(void* data, wl_buffer* buf) { static_cast<WaylandViewSurface*>(data)->handleBufferReleased(buf); }

const wl_buffer_listener kBufferListener = {
    &bufferRelease,
};

}  // namespace

WaylandViewSurface::WaylandViewSurface(QObject* parent) : QObject(parent)
{
    renderTimer_ = std::make_unique<QTimer>(this);
    renderTimer_->setSingleShot(true);
    connect(renderTimer_.get(), &QTimer::timeout, this, &WaylandViewSurface::renderFrame);
}

WaylandViewSurface::~WaylandViewSurface() { detach(); }

bool WaylandViewSurface::attach(ScopedFd waylandFd, QQuickItem* rootItem, DisconnectedCallback onDisconnected)
{
    detach();
    if (!waylandFd.valid() || rootItem == nullptr) return false;

    onDisconnected_ = std::move(onDisconnected);
    rootItem_ = rootItem;

    // Initial size falls back to rootItem's implicit size (or 800x600) when configure(0, 0) arrives [Q3-C6].
    const int initW = rootItem->implicitWidth() >= 1.0
        ? clampDim(static_cast<int>(std::lround(rootItem->implicitWidth())))
        : kDefaultWidth;
    const int initH = rootItem->implicitHeight() >= 1.0
        ? clampDim(static_cast<int>(std::lround(rootItem->implicitHeight())))
        : kDefaultHeight;
    configuredSize_ = QSize(initW, initH);

    // `wl_display_connect_to_fd` takes ownership of the descriptor on success and closes it on failure.
    display_ = wl_display_connect_to_fd(waylandFd.release());
    if (display_ == nullptr) {
        detach();
        return false;
    }

    xkbCtx_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    registry_ = wl_display_get_registry(display_);
    if (registry_ == nullptr) {
        detach();
        return false;
    }
    wl_registry_add_listener(registry_, &kRegistryListener, this);

    // Single synchronous roundtrip to discover the 6 globals offered by FormACompositor.
    if (wl_display_roundtrip(display_) < 0 || compositor_ == nullptr || shm_ == nullptr || wmBase_ == nullptr) {
        detach();
        return false;
    }

    surface_ = wl_compositor_create_surface(compositor_);
    if (surface_ == nullptr) {
        detach();
        return false;
    }
    xdgSurface_ = xdg_wm_base_get_xdg_surface(wmBase_, surface_);
    if (xdgSurface_ == nullptr) {
        detach();
        return false;
    }
    xdg_surface_add_listener(xdgSurface_, &kXdgSurfaceListener, this);

    xdgToplevel_ = xdg_surface_get_toplevel(xdgSurface_);
    if (xdgToplevel_ == nullptr) {
        detach();
        return false;
    }
    xdg_toplevel_add_listener(xdgToplevel_, &kXdgToplevelListener, this);

    // Build offscreen software QQuickRenderControl + QQuickWindow (NEVER call show() [Q3-C4]).
    renderControl_ = std::make_unique<QQuickRenderControl>();
    quickWindow_ = std::make_unique<QQuickWindow>(renderControl_.get());
    lcn::qt::sandbox::allowWindow(quickWindow_.get());
    resizeWindow();
    rootItem->setParentItem(quickWindow_->contentItem());
    rootItem->setSize(QSizeF(configuredSize_));

    // In Qt 6 software mode (`QSGRendererInterface::Software`), `QQuickRenderControl::initialize()`
    // sets up `QSGSoftwareRenderContext` and returns `false` solely because no `QRhi` is created.
    // Check the window's live `rendererInterface()` (not static `QQuickWindow::graphicsApi()`).
    const bool initOk = renderControl_->initialize();
    const QSGRendererInterface* ri = quickWindow_->rendererInterface();
    const bool isSoftware = (ri != nullptr && ri->graphicsApi() == QSGRendererInterface::Software);
    if (!initOk && !isSoftware) {
        detach();
        return false;
    }

    connect(renderControl_.get(), &QQuickRenderControl::renderRequested, this, &WaylandViewSurface::scheduleRender);
    connect(renderControl_.get(), &QQuickRenderControl::sceneChanged, this, &WaylandViewSurface::scheduleRender);

    // Initial empty commit triggers compositor's first `xdg_surface.configure`.
    wl_surface_commit(surface_);
    if (wl_display_flush(display_) < 0 && errno != EAGAIN) {
        detach();
        return false;
    }

    const int wlFd = wl_display_get_fd(display_);
    wlNotifier_ = std::make_unique<QSocketNotifier>(wlFd, QSocketNotifier::Read, this);
    connect(wlNotifier_.get(), &QSocketNotifier::activated, this, &WaylandViewSurface::onWaylandReadable);

    return true;
}

void WaylandViewSurface::detach()
{
    if (detaching_) return;
    detaching_ = true;

    if (renderTimer_) renderTimer_->stop();
    wlNotifier_.reset();

    // [Q3-C3] Unparent `rootItem` BEFORE destroying `QQuickWindow` / `QQuickRenderControl`!
    if (rootItem_) {
        rootItem_->setParentItem(nullptr);
    }
    if (quickWindow_) {
        QWindowSystemInterface::handleFocusWindowChanged(nullptr, Qt::ActiveWindowFocusReason);
    }
    quickWindow_.reset();
    renderControl_.reset();
    rootItem_.clear();

    if (frameCallback_ != nullptr) {
        wl_callback_destroy(frameCallback_);
        frameCallback_ = nullptr;
    }
    destroyAllShmSlots();
    backingImage_ = QImage();

    if (xdgToplevel_ != nullptr) {
        xdg_toplevel_destroy(xdgToplevel_);
        xdgToplevel_ = nullptr;
    }
    if (xdgSurface_ != nullptr) {
        xdg_surface_destroy(xdgSurface_);
        xdgSurface_ = nullptr;
    }
    if (surface_ != nullptr) {
        wl_surface_destroy(surface_);
        surface_ = nullptr;
    }
    if (keyboard_ != nullptr) {
        wl_keyboard_destroy(keyboard_);
        keyboard_ = nullptr;
    }
    if (pointer_ != nullptr) {
        wl_pointer_destroy(pointer_);
        pointer_ = nullptr;
    }
    if (seat_ != nullptr) {
        wl_seat_destroy(seat_);
        seat_ = nullptr;
    }
    if (output_ != nullptr) {
        wl_output_destroy(output_);
        output_ = nullptr;
    }
    if (wmBase_ != nullptr) {
        xdg_wm_base_destroy(wmBase_);
        wmBase_ = nullptr;
    }
    if (shm_ != nullptr) {
        wl_shm_destroy(shm_);
        shm_ = nullptr;
    }
    if (compositor_ != nullptr) {
        wl_compositor_destroy(compositor_);
        compositor_ = nullptr;
    }
    if (registry_ != nullptr) {
        wl_registry_destroy(registry_);
        registry_ = nullptr;
    }
    if (display_ != nullptr) {
        wl_display_disconnect(display_);
        display_ = nullptr;
    }

    if (xkbState_ != nullptr) {
        xkb_state_unref(xkbState_);
        xkbState_ = nullptr;
    }
    if (xkbKeymap_ != nullptr) {
        xkb_keymap_unref(xkbKeymap_);
        xkbKeymap_ = nullptr;
    }
    if (xkbCtx_ != nullptr) {
        xkb_context_unref(xkbCtx_);
        xkbCtx_ = nullptr;
    }

    configured_ = false;
    renderPending_ = false;
    waitingFrameCallback_ = false;
    pointerInside_ = false;
    mouseButtons_ = Qt::NoButton;
    keyMods_ = Qt::NoModifier;
    onDisconnected_ = nullptr;
    detaching_ = false;
}

void WaylandViewSurface::notifyDisconnected()
{
    auto cb = std::move(onDisconnected_);
    detach();
    if (cb) cb();
}

void WaylandViewSurface::handleGlobal(std::uint32_t name, const char* interface, std::uint32_t version)
{
    if (interface == nullptr || registry_ == nullptr) return;
    if (std::strcmp(interface, wl_compositor_interface.name) == 0 && compositor_ == nullptr) {
        compositor_ = static_cast<wl_compositor*>(
            wl_registry_bind(registry_, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0 && shm_ == nullptr) {
        shm_ = static_cast<wl_shm*>(wl_registry_bind(registry_, name, &wl_shm_interface, 1u));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0 && wmBase_ == nullptr) {
        wmBase_ = static_cast<xdg_wm_base*>(
            wl_registry_bind(registry_, name, &xdg_wm_base_interface, std::min(version, 2u)));
        if (wmBase_ != nullptr) {
            xdg_wm_base_add_listener(wmBase_, &kWmBaseListener, this);
        }
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0 && seat_ == nullptr) {
        seat_ = static_cast<wl_seat*>(wl_registry_bind(registry_, name, &wl_seat_interface, std::min(version, 5u)));
        if (seat_ != nullptr) {
            wl_seat_add_listener(seat_, &kSeatListener, this);
        }
    } else if (std::strcmp(interface, wl_output_interface.name) == 0 && output_ == nullptr) {
        output_
            = static_cast<wl_output*>(wl_registry_bind(registry_, name, &wl_output_interface, std::min(version, 2u)));
    }
}

void WaylandViewSurface::handleWmBasePing(std::uint32_t serial)
{
    if (wmBase_ != nullptr) {
        xdg_wm_base_pong(wmBase_, serial);
        if (display_ != nullptr) (void)wl_display_flush(display_);
    }
}

void WaylandViewSurface::handleXdgToplevelConfigure(std::int32_t width, std::int32_t height)
{
    // [Q3-C6] width == 0 or height == 0 means client keeps its current/implicit size, NOT 1x1!
    const int w = width > 0 ? clampDim(width) : configuredSize_.width();
    const int h = height > 0 ? clampDim(height) : configuredSize_.height();
    pendingSize_ = QSize(w, h);
}

void WaylandViewSurface::handleXdgSurfaceConfigure(std::uint32_t serial)
{
    if (xdgSurface_ == nullptr) return;
    xdg_surface_ack_configure(xdgSurface_, serial);
    if (pendingSize_.isValid() && pendingSize_.width() > 0 && pendingSize_.height() > 0) {
        configuredSize_ = pendingSize_;
        pendingSize_ = QSize(0, 0);
    }
    configured_ = true;
    if (quickWindow_) resizeWindow();
    if (rootItem_) {
        rootItem_->setSize(QSizeF(configuredSize_));
    }
    scheduleRender();
}

void WaylandViewSurface::resizeWindow()
{
    // The window never gets a native window, so no resize event sizes its content item: it would stay 0x0, and with it
    // the overlay that Qt Quick Controls places menus, dialogs and other popups in. QQuickWidget does the same for its
    // window. The window comes first: the overlay takes its position from both sizes when the content item changes.
    quickWindow_->setGeometry(0, 0, configuredSize_.width(), configuredSize_.height());
    quickWindow_->contentItem()->setSize(QSizeF(configuredSize_));
}

void WaylandViewSurface::handleXdgToplevelClose() { notifyDisconnected(); }

void WaylandViewSurface::handleSeatCapabilities(std::uint32_t caps)
{
    if (seat_ == nullptr) return;
    const bool hasPointer = (caps & WL_SEAT_CAPABILITY_POINTER) != 0u;
    const bool hasKeyboard = (caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0u;

    if (hasPointer && pointer_ == nullptr) {
        pointer_ = wl_seat_get_pointer(seat_);
        if (pointer_ != nullptr) wl_pointer_add_listener(pointer_, &kPointerListener, this);
    } else if (!hasPointer && pointer_ != nullptr) {
        wl_pointer_destroy(pointer_);
        pointer_ = nullptr;
    }

    if (hasKeyboard && keyboard_ == nullptr) {
        keyboard_ = wl_seat_get_keyboard(seat_);
        if (keyboard_ != nullptr) wl_keyboard_add_listener(keyboard_, &kKeyboardListener, this);
    } else if (!hasKeyboard && keyboard_ != nullptr) {
        wl_keyboard_destroy(keyboard_);
        keyboard_ = nullptr;
    }
}

void WaylandViewSurface::handlePointerEnter(double x, double y)
{
    pointerInside_ = true;
    pointerX_ = x;
    pointerY_ = y;
    if (!quickWindow_) return;
    // Not as a move: Qt drops one that ends where the last one did, and the pointer may come back where it left.
    const QWindow* window = quickWindow_.get();
    const QPointF pt(x, y);
    QWindowSystemInterface::handleEnterEvent<QWindowSystemInterface::SynchronousDelivery>(
        quickWindow_.get(), QHighDpi::toNativeLocalPosition(pt, window), QHighDpi::toNativeGlobalPosition(pt, window));
}

void WaylandViewSurface::handlePointerLeave()
{
    pointerInside_ = false;
    if (!quickWindow_) return;
    // Without it a tooltip stays open, and a row stays lit, after the pointer has left the view.
    QWindowSystemInterface::handleLeaveEvent<QWindowSystemInterface::SynchronousDelivery>(quickWindow_.get());
}

void WaylandViewSurface::handlePointerMotion(std::uint32_t time, double x, double y)
{
    pointerTime_ = notBefore(pointerTime_, time);
    pointerX_ = x;
    pointerY_ = y;
    reportMouse(QEvent::MouseMove, Qt::NoButton);
}

void WaylandViewSurface::handlePointerButton(std::uint32_t time, std::uint32_t button, std::uint32_t state)
{
    if (!quickWindow_) return;
    const Qt::MouseButton qtBtn = linuxBtnToQt(button);
    if (qtBtn == Qt::NoButton) return;
    const bool pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
    pointerTime_ = notBefore(pointerTime_, time);
    if (pressed) {
        mouseButtons_ |= qtBtn;
    } else {
        mouseButtons_ &= ~qtBtn;
    }
    // `Menu.popup()` opens a menu at the platform's cursor, which nothing else moves here.
    QCursor::setPos(QPointF(pointerX_, pointerY_).toPoint());
    reportMouse(pressed ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease, qtBtn);
}

void WaylandViewSurface::reportMouse(QEvent::Type type, Qt::MouseButton button)
{
    if (!quickWindow_) return;
    // As a platform plugin reports it. For an event that is only sent to the window Qt does not note where and when a
    // press was, so a TapHandler, and with it a right-click menu, takes a click for a drag. It makes no double click
    // either.
    const QWindow* window = quickWindow_.get();
    const QPointF pt(pointerX_, pointerY_);
    QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(quickWindow_.get(),
        pointerTime_, QHighDpi::toNativeLocalPosition(pt, window), QHighDpi::toNativeGlobalPosition(pt, window),
        mouseButtons_, button, type, keyMods_);
}

void WaylandViewSurface::handlePointerAxis(std::uint32_t time, std::uint32_t axis, double value)
{
    if (!quickWindow_) return;
    const QPointF pt(pointerX_, pointerY_);
    // In eighths of a degree, 120 a notch, of Wayland's 10: `sendWheel` in `FormACompositor.cpp` sends it so.
    const int delta = static_cast<int>(std::lround(-value * 12.0));
    const QPoint angleDelta = (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) ? QPoint(0, delta) : QPoint(delta, 0);
    // With the time, as the mouse: a Flickable drops a turn that comes no later than its last event. The two halves of
    // a turn both ways come at the same time, and so may several turns.
    pointerTime_ = notBefore(pointerTime_ + 1, time);
    const QWindow* window = quickWindow_.get();
    QWindowSystemInterface::handleWheelEvent(quickWindow_.get(), pointerTime_,
        QHighDpi::toNativeLocalPosition(pt, window), QHighDpi::toNativeGlobalPosition(pt, window), QPoint(), angleDelta,
        keyMods_);
    QWindowSystemInterface::flushWindowSystemEvents();  // Before the button that may come next.
}

void WaylandViewSurface::handleKeyboardKeymap(std::uint32_t format, int fd, std::uint32_t size)
{
    ScopedFd owned(fd);
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || xkbCtx_ == nullptr || size == 0u || size > kMaxKeymapBytes) {
        return;
    }
    // [Q3-R3] Verify underlying fd byte length before mmap so a truncated keymap fd cannot SIGBUS.
    struct stat keymapStat{};
    if (::fstat(owned.get(), &keymapStat) != 0 || keymapStat.st_size < static_cast<off_t>(size)) {
        return;
    }
    // [Q3-C6] MUST map with MAP_PRIVATE because compositor seals keymap fds (MAP_SHARED fails EACCES).
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, owned.get(), 0);
    if (map == MAP_FAILED) return;

    const auto* buf = static_cast<const char*>(map);
    const std::size_t textLen = (size > 0u && buf[size - 1u] == '\0') ? (size - 1u) : size;
    xkb_keymap* km
        = xkb_keymap_new_from_buffer(xkbCtx_, buf, textLen, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    ::munmap(map, size);

    if (km == nullptr) return;
    xkb_state* st = xkb_state_new(km);
    if (st == nullptr) {
        xkb_keymap_unref(km);
        return;
    }
    if (xkbState_ != nullptr) xkb_state_unref(xkbState_);
    if (xkbKeymap_ != nullptr) xkb_keymap_unref(xkbKeymap_);
    xkbKeymap_ = km;
    xkbState_ = st;
}

void WaylandViewSurface::handleKeyboardEnter()
{
    if (!quickWindow_) return;
    // [Q3-C6] Activate offscreen QQuickWindow focus so QML TextInput / Keys.onPressed receive QKeyEvents!
    QWindowSystemInterface::handleFocusWindowChanged(quickWindow_.get(), Qt::ActiveWindowFocusReason);
    QFocusEvent fe(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
    QCoreApplication::sendEvent(quickWindow_.get(), &fe);
    if (rootItem_ && quickWindow_->activeFocusItem() == nullptr) {
        rootItem_->forceActiveFocus(Qt::ActiveWindowFocusReason);
    }
}

void WaylandViewSurface::handleKeyboardLeave()
{
    if (!quickWindow_) return;
    QFocusEvent fe(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
    QCoreApplication::sendEvent(quickWindow_.get(), &fe);
    QWindowSystemInterface::handleFocusWindowChanged(nullptr, Qt::ActiveWindowFocusReason);
}

void WaylandViewSurface::handleKeyboardKey(std::uint32_t key, std::uint32_t state)
{
    if (!quickWindow_) return;
    const xkb_keycode_t code = key + 8u;
    xkb_keysym_t sym = XKB_KEY_NoSymbol;
    QString text;
    if (xkbState_ != nullptr) {
        sym = xkb_state_key_get_one_sym(xkbState_, code);
        char utf8[64];
        const int n = xkb_state_key_get_utf8(xkbState_, code, utf8, sizeof(utf8));
        if (n > 0) {
            text = QString::fromUtf8(utf8, std::min(n, static_cast<int>(sizeof(utf8) - 1u)));
        }
    }
    const int qtKey = xkbSymToQtKey(sym);
    const QEvent::Type evType = (state == WL_KEYBOARD_KEY_STATE_PRESSED) ? QEvent::KeyPress : QEvent::KeyRelease;
    QKeyEvent ev(evType, qtKey, keyMods_, text);
    QCoreApplication::sendEvent(quickWindow_.get(), &ev);
}

void WaylandViewSurface::handleKeyboardModifiers(
    std::uint32_t modsDepressed, std::uint32_t modsLatched, std::uint32_t modsLocked, std::uint32_t group)
{
    if (xkbState_ == nullptr) return;
    xkb_state_update_mask(xkbState_, modsDepressed, modsLatched, modsLocked, 0, 0, group);
    Qt::KeyboardModifiers m = Qt::NoModifier;
    if (xkb_state_mod_name_is_active(xkbState_, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) {
        m |= Qt::ShiftModifier;
    }
    if (xkb_state_mod_name_is_active(xkbState_, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) {
        m |= Qt::ControlModifier;
    }
    if (xkb_state_mod_name_is_active(xkbState_, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) {
        m |= Qt::AltModifier;
    }
    if (xkb_state_mod_name_is_active(xkbState_, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) {
        m |= Qt::MetaModifier;
    }
    keyMods_ = m;
}

void WaylandViewSurface::handleFrameDone()
{
    if (frameCallback_ != nullptr) {
        wl_callback_destroy(frameCallback_);
        frameCallback_ = nullptr;
    }
    waitingFrameCallback_ = false;
    if (renderPending_) {
        scheduleRender();
    }
}

void WaylandViewSurface::handleBufferReleased(wl_buffer* buf)
{
    for (ShmSlot& s : slots_) {
        if (s.buffer == buf) {
            s.busy = false;
            if (renderPending_ && !waitingFrameCallback_) {
                scheduleRender();
            }
            return;
        }
    }
}

void WaylandViewSurface::onWaylandReadable()
{
    if (display_ == nullptr) return;
    while (wl_display_prepare_read(display_) != 0) {
        if (wl_display_dispatch_pending(display_) < 0) {
            notifyDisconnected();
            return;
        }
    }
    if (wl_display_flush(display_) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(display_);
        notifyDisconnected();
        return;
    }
    if (wl_display_read_events(display_) < 0) {
        notifyDisconnected();
        return;
    }
    if (wl_display_dispatch_pending(display_) < 0 || wl_display_get_error(display_) != 0) {
        notifyDisconnected();
        return;
    }
}

void WaylandViewSurface::scheduleRender()
{
    renderPending_ = true;
    if (!configured_ || waitingFrameCallback_ || display_ == nullptr) return;
    if (!renderTimer_->isActive()) {
        renderTimer_->start(0);
    }
}

WaylandViewSurface::ShmSlot* WaylandViewSurface::acquireShmSlot(int width, int height)
{
    const int w = clampDim(width);
    const int h = clampDim(height);
    const std::uint64_t stride = static_cast<std::uint64_t>(w) * 4u;
    const std::uint64_t byteSize = stride * static_cast<std::uint64_t>(h);
    if (byteSize == 0u || byteSize > 64ULL * 1024ULL * 1024ULL) return nullptr;

    ShmSlot* freeSlot = nullptr;
    for (ShmSlot& s : slots_) {
        if (!s.busy && s.buffer != nullptr && s.width == w && s.height == h) {
            return &s;
        }
        if (!s.busy && freeSlot == nullptr) {
            freeSlot = &s;
        }
    }
    if (freeSlot == nullptr) return nullptr;

    destroyShmSlot(*freeSlot);

    // [Q3-C1] Seal memfd size (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) so compositor reads can
    // never SIGBUS from size truncation.
    const int fd = ::memfd_create("lcn-view-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return nullptr;
    if (::ftruncate(fd, static_cast<off_t>(byteSize)) != 0) {
        ::close(fd);
        return nullptr;
    }
    if (::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        ::close(fd);
        return nullptr;
    }
    void* mem = ::mmap(nullptr, static_cast<std::size_t>(byteSize), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        ::close(fd);
        return nullptr;
    }

    wl_shm_pool* pool = wl_shm_create_pool(shm_, fd, static_cast<std::int32_t>(byteSize));
    if (pool == nullptr) {
        ::munmap(mem, static_cast<std::size_t>(byteSize));
        ::close(fd);
        return nullptr;
    }
    wl_buffer* buf
        = wl_shm_pool_create_buffer(pool, 0, w, h, static_cast<std::int32_t>(stride), WL_SHM_FORMAT_ARGB8888);
    if (buf == nullptr) {
        wl_shm_pool_destroy(pool);
        ::munmap(mem, static_cast<std::size_t>(byteSize));
        ::close(fd);
        return nullptr;
    }
    wl_buffer_add_listener(buf, &kBufferListener, this);

    freeSlot->fd = fd;
    freeSlot->data = mem;
    freeSlot->byteSize = static_cast<std::size_t>(byteSize);
    freeSlot->width = w;
    freeSlot->height = h;
    freeSlot->pool = pool;
    freeSlot->buffer = buf;
    freeSlot->busy = false;
    return freeSlot;
}

void WaylandViewSurface::destroyShmSlot(ShmSlot& slot)
{
    if (slot.buffer != nullptr) {
        wl_buffer_destroy(slot.buffer);
        slot.buffer = nullptr;
    }
    if (slot.pool != nullptr) {
        wl_shm_pool_destroy(slot.pool);
        slot.pool = nullptr;
    }
    if (slot.data != nullptr) {
        ::munmap(slot.data, slot.byteSize);
        slot.data = nullptr;
    }
    if (slot.fd >= 0) {
        ::close(slot.fd);
        slot.fd = -1;
    }
    slot.byteSize = 0;
    slot.width = 0;
    slot.height = 0;
    slot.busy = false;
}

void WaylandViewSurface::destroyAllShmSlots()
{
    for (ShmSlot& s : slots_) destroyShmSlot(s);
}

void WaylandViewSurface::renderFrame()
{
    if (!configured_ || display_ == nullptr || surface_ == nullptr || !quickWindow_ || !renderControl_) {
        return;
    }
    if (waitingFrameCallback_) return;

    const int w = clampDim(configuredSize_.width());
    const int h = clampDim(configuredSize_.height());
    ShmSlot* slot = acquireShmSlot(w, h);
    if (slot == nullptr) {
        // Both slots currently held by compositor; wait for `wl_buffer.release`.
        return;
    }

    renderPending_ = false;
    if (backingImage_.size() != QSize(w, h) || backingImage_.format() != QImage::Format_ARGB32_Premultiplied) {
        backingImage_ = QImage(w, h, QImage::Format_ARGB32_Premultiplied);
        if (backingImage_.isNull()) return;
        backingImage_.fill(Qt::transparent);
    }

    quickWindow_->setRenderTarget(QQuickRenderTarget::fromPaintDevice(&backingImage_));
    renderControl_->polishItems();
    renderControl_->beginFrame();
    renderControl_->sync();
    renderControl_->render();
    renderControl_->endFrame();

    const std::size_t rowBytes = static_cast<std::size_t>(w) * 4u;
    auto* dst = static_cast<uchar*>(slot->data);
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst + static_cast<std::size_t>(y) * rowBytes, backingImage_.constScanLine(y), rowBytes);
    }

    slot->busy = true;
    wl_surface_attach(surface_, slot->buffer, 0, 0);
    wl_surface_damage_buffer(surface_, 0, 0, w, h);
    frameCallback_ = wl_surface_frame(surface_);
    if (frameCallback_ != nullptr) {
        wl_callback_add_listener(frameCallback_, &kFrameListener, this);
        waitingFrameCallback_ = true;
    }
    wl_surface_commit(surface_);
    if (wl_display_flush(display_) < 0 && errno != EAGAIN) {
        notifyDisconnected();
    }
}

}  // namespace lcn::qt_host

#endif  // defined(__linux__)
