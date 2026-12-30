#include "lcn/qt/embed/FormACompositor.hpp"

#include "lcn-view-keyboard-v1-server-protocol.h"

#include <QEnterEvent>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QHash>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QWidget>

#include <qpa/qwindowsysteminterface_p.h>

#include <QtWaylandCompositor/QWaylandBufferRef>
#include <QtWaylandCompositor/QWaylandClient>
#include <QtWaylandCompositor/QWaylandCompositor>
#include <QtWaylandCompositor/QWaylandKeyboard>
#include <QtWaylandCompositor/QWaylandOutput>
#include <QtWaylandCompositor/QWaylandOutputMode>
#include <QtWaylandCompositor/QWaylandSeat>
#include <QtWaylandCompositor/QWaylandSurface>
#include <QtWaylandCompositor/QWaylandView>
#include <QtWaylandCompositor/QWaylandXdgShell>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace lcn::qt::embed {

namespace {

constexpr int kMaxSurfaceDim = 4096;
constexpr QSize kDefaultSurfaceSize(800, 600);

struct ViewKey {
    QString moduleName;
    QString instanceId;

    bool operator<(const ViewKey& other) const
    {
        if (moduleName != other.moduleName) return moduleName < other.moduleName;
        return instanceId < other.instanceId;
    }
};

// Strict 7-global allowlist [PRESENTATION-PROFILE.md §4, Q3-C1/NC2, G1484]:
// NO wl_data_device_manager (clipboard/DnD), NO primary selection, NO screencopy, NO dmabuf,
// NO private Qt globals. The seventh, ours, has no request: a view gets its keys by it, and can send nothing.
bool isAllowedWaylandGlobal(const char* ifaceName)
{
    if (!ifaceName) return false;
    return std::strcmp(ifaceName, "wl_compositor") == 0 || std::strcmp(ifaceName, "wl_subcompositor") == 0
        || std::strcmp(ifaceName, "wl_shm") == 0 || std::strcmp(ifaceName, "wl_seat") == 0
        || std::strcmp(ifaceName, "wl_output") == 0 || std::strcmp(ifaceName, "xdg_wm_base") == 0
        || std::strcmp(ifaceName, lcn_view_keyboard_v1_interface.name) == 0;
}

bool waylandGlobalFilter(const wl_client* /*client*/, const wl_global* global, void* /*data*/)
{
    const wl_interface* iface = wl_global_get_interface(global);
    return iface != nullptr && isAllowedWaylandGlobal(iface->name);
}

// RAII helper that creates a short private 0700 directory for an absolute Wayland socket path
// passed directly to `QWaylandCompositor::setSocketName(...)` (bypassing `XDG_RUNTIME_DIR` and
// never mutating process-global `environ`), then unlinks the ephemeral socket & lock file and
// removes the directory immediately after `create()` so ZERO files remain on disk [Q3-R3].
class EphemeralWaylandSocketGuard {
public:
    EphemeralWaylandSocketGuard() = default;
    ~EphemeralWaylandSocketGuard() { cleanup(); }

    bool enter(QString* errOut)
    {
        char tmpl[] = "/tmp/lcn-wl-XXXXXX";
        char* d = ::mkdtemp(tmpl);
        if (!d) {
            if (errOut)
                *errOut = QStringLiteral("mkdtemp failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
            return false;
        }
        ::chmod(d, 0700);
        tempDir_ = d;
        socketPath_ = tempDir_ + "/s";
        active_ = true;
        return true;
    }

    const std::string& socketPath() const noexcept { return socketPath_; }

    void cleanup()
    {
        if (!active_) return;
        active_ = false;
        if (!socketPath_.empty()) {
            const std::string lock = socketPath_ + ".lock";
            ::unlink(socketPath_.c_str());
            ::unlink(lock.c_str());
            socketPath_.clear();
        }
        if (!tempDir_.empty()) {
            ::rmdir(tempDir_.c_str());
            tempDir_.clear();
        }
    }

private:
    bool active_ = false;
    std::string tempDir_;
    std::string socketPath_;
};

// Calls `send` with each of a client's resources of an interface.
template <typename Send> void toEach(wl_client* client, const wl_interface& interface, Send send)
{
    struct Call {
        const char* name;
        Send& send;
    } call{interface.name, send};
    if (client == nullptr) return;
    wl_client_for_each_resource(
        client,
        [](wl_resource* resource, void* data) {
            const auto* c = static_cast<const Call*>(data);
            if (std::strcmp(wl_resource_get_class(resource), c->name) == 0) c->send(resource);
            return WL_ITERATOR_CONTINUE;
        },
        &call);
}

// Sends a turn of the wheel to a client in Wayland's unit, 10 for a notch of 120, and with its fraction.
// `WaylandViewSurface::handlePointerAxis` makes eighths of a degree of it again. `QWaylandPointer` would cut it to a
// whole number, and a Flickable goes further by fewer and larger turns.
void sendWheel(wl_client* client, std::uint32_t time, std::uint32_t axis, int turn)
{
    if (turn == 0) return;
    toEach(client, wl_pointer_interface,
        [&](wl_resource* pointer) { wl_pointer_send_axis(pointer, time, axis, wl_fixed_from_double(-turn / 12.0)); });
}

void bindViewKeyboard(wl_client* client, void* /*data*/, std::uint32_t version, std::uint32_t id)
{
    wl_resource* resource = wl_resource_create(client, &lcn_view_keyboard_v1_interface, static_cast<int>(version), id);
    if (resource == nullptr) wl_client_post_no_memory(client);
}

// Qt's compositor takes every key of the whole program and works it out again by a layout of its own, which is `us`: a
// person with any other keyboard typed wrong letters into the embedder too, and without keyboard files it ended the
// program [G1484]. It does so in a handler that Qt takes only when there is none yet. False when one was there first.
bool keepKeysAsTheDesktopSaysThem()
{
    static QWindowSystemEventHandler plain;
    QWindowSystemInterfacePrivate::installWindowSystemEventHandler(&plain);
    return QWindowSystemInterfacePrivate::eventHandler == &plain;
}

// What dead keys and the Compose key make of the keys after them, by the table of the person's language. Qt does the
// same only in a field that takes input methods, and a password typed into an app would then pass through one.
class Composer {
public:
    enum class Outcome { Nothing, Waits, Made };

    Composer() = default;
    ~Composer()
    {
        xkb_compose_state_unref(state_);
        xkb_compose_table_unref(table_);
        xkb_context_unref(context_);
    }
    Composer(const Composer&) = delete;
    Composer& operator=(const Composer&) = delete;

    Outcome press(xkb_keysym_t sign, QString* made)
    {
        if (sign == XKB_KEY_NoSymbol || !load()) return Outcome::Nothing;
        // Shift, between an accent and its capital.
        if (xkb_compose_state_feed(state_, sign) == XKB_COMPOSE_FEED_IGNORED) return Outcome::Nothing;
        const xkb_compose_status status = xkb_compose_state_get_status(state_);
        if (status == XKB_COMPOSE_COMPOSING) return Outcome::Waits;
        if (status == XKB_COMPOSE_COMPOSED) {
            QByteArray text(xkb_compose_state_get_utf8(state_, nullptr, 0) + 1, '\0');
            xkb_compose_state_get_utf8(state_, text.data(), static_cast<std::size_t>(text.size()));
            *made = QString::fromUtf8(text.constData());
        }
        reset();
        return status == XKB_COMPOSE_COMPOSED ? Outcome::Made : Outcome::Nothing;
    }

    void reset()
    {
        if (state_ != nullptr) xkb_compose_state_reset(state_);
    }

private:
    bool load()
    {
        if (std::exchange(tried_, true)) return state_ != nullptr;
        context_ = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
        if (context_ == nullptr) return false;
        // By the variables, as `setlocale` reads them: the language itself need not be installed where this runs.
        QByteArray language;
        for (const char* name : {"LC_ALL", "LC_CTYPE", "LANG"}) {
            language = qgetenv(name);
            if (!language.isEmpty()) break;
        }
        for (const QByteArray& l : {language, QByteArray("C")}) {  // "C" is the library's name for the US table.
            if (table_ != nullptr || l.isEmpty()) continue;
            table_ = xkb_compose_table_new_from_locale(context_, l.constData(), XKB_COMPOSE_COMPILE_NO_FLAGS);
        }
        if (table_ != nullptr) state_ = xkb_compose_state_new(table_, XKB_COMPOSE_STATE_NO_FLAGS);
        return state_ != nullptr;
    }

    bool tried_ = false;
    xkb_context* context_ = nullptr;
    xkb_compose_table* table_ = nullptr;
    xkb_compose_state* state_ = nullptr;
};

// Qt's would tell every view that asks `wl_seat` for it a layout [G1484]. The seat still has one, for Qt uses it
// unasked when the program goes into the background.
class NobodysKeyboard final : public QWaylandKeyboard {
public:
    using QWaylandKeyboard::QWaylandKeyboard;
    void addClient(QWaylandClient* /*client*/, std::uint32_t /*id*/, std::uint32_t /*version*/) override {}
};

class ViewCompositor final : public QWaylandCompositor {
protected:
    QWaylandKeyboard* createKeyboardDevice(QWaylandSeat* seat) override { return new NobodysKeyboard(seat); }
};

// Closes a client's connection as it goes itself, so that `deleteLater` can say when.
class ClientEnd final : public QObject {
public:
    explicit ClientEnd(QWaylandClient* client) : client_(client) {}
    ~ClientEnd() override
    {
        if (client_) client_->close();
    }

private:
    QPointer<QWaylandClient> client_;
};

}  // namespace

struct FormACompositor::Impl {
    class SurfaceView;
    class SurfaceWidget;

    struct ClientRecord {
        ViewKey key;
        wl_client* rawClient = nullptr;
        QPointer<QWaylandClient> qClient;
        bool hasToplevel = false;
        QPointer<QWaylandSurface> surface;
        QPointer<QWaylandXdgSurface> xdgSurface;
        QPointer<QWaylandXdgToplevel> toplevel;
        QPointer<SurfaceView> view;
        QPointer<SurfaceWidget> widget;
        QImage lastFrame;
        // What `modifiers` told it last.
        Qt::KeyboardModifiers heldAtPointer;
        // Set while `viewSurfaceMounted` is on its way.
        bool* endedWhileMounting = nullptr;
    };

    FormACompositor* owner = nullptr;
    const lcn_trusted_qt_host_v1_t* hostTable = nullptr;
    bool running = false;
    bool trustedDialogOpen = false;
    bool observerRegistered = false;

    std::unique_ptr<QWaylandCompositor> compositor;
    std::unique_ptr<QWaylandOutput> output;
    std::unique_ptr<QWaylandXdgShell> xdgShell;

    std::map<ViewKey, std::unique_ptr<ClientRecord>> clientsByKey;
    QHash<const wl_client*, ClientRecord*> clientsByRaw;
    QHash<std::uint32_t, ViewKey> pendingPings;
    // What is left of ended views: widgets, Wayland views, and a `ClientEnd` for each client.
    std::vector<QPointer<QObject>> remains;
    bool flushing = false;

    // The view that has the keyboard, and its keys that are down.
    struct DownKey {
        quint32 number = 0;  // 0 when nobody said it.
        int key = 0;
    };
    ClientRecord* typedInto = nullptr;
    std::vector<DownKey> downKeys;
    Composer composer;

    int rejectedToplevelCount = 0;
    int rejectedUnknownClientToplevelCount = 0;
    int shmAccessCount = 0;

    static void trustedDialogObserver(void* user, int anyOpen)
    {
        auto* self = static_cast<FormACompositor*>(user);
        if (self) self->setTrustedDialogOpen(anyOpen != 0);
    }

    void handleToplevelCreated(QWaylandXdgToplevel* toplevel, QWaylandXdgSurface* xdgSurface);
    void handlePopupCreated(QWaylandXdgPopup* popup, QWaylandXdgSurface* xdgSurface);
    void handleClientDestroyed(wl_client* rawClient);
    void handleSurfaceSnapshot(ClientRecord* rec, const QWaylandBufferRef& buffer);
    void cleanupRecordSurface(ClientRecord* rec, bool emitUnmounted);
    // To no view with nullptr. The one that had it hears that its keys are released.
    void giveKeyboard(ClientRecord* rec);
    void sendKey(const QKeyEvent& event);
    // Before a pointer event: with which keys held it comes.
    void tellHeldKeys(ClientRecord* rec, Qt::KeyboardModifiers held);
    void removeLater(QObject* what);
    void removeRemains();
    // Later in this pass of the event loop, once for all that waits. A write that fails destroys the client, and the
    // client may be in the middle of a request, or its widget of an event. Qt's `sendFrameCallbacks` writes too;
    // without a frame since the last time it does nothing.
    void flushLater()
    {
        if (std::exchange(flushing, true)) return;
        QMetaObject::invokeMethod(
            owner,
            [this]() {
                flushing = false;
                if (output) output->sendFrameCallbacks();
                if (compositor && compositor->display()) wl_display_flush_clients(compositor->display());
            },
            Qt::QueuedConnection);
    }
};

// Custom QWaylandView that snapshots committed `wl_shm` buffers strictly inside
// `wl_shm_buffer_begin_access` / `wl_shm_buffer_end_access` [Q3-C1] so a hostile view calling
// `ftruncate(fd, 0)` can NEVER SIGBUS-crash the embedder.
class FormACompositor::Impl::SurfaceView final : public QWaylandView {
public:
    SurfaceView(Impl* impl, ClientRecord* rec, QObject* renderObject, QObject* parent)
        : QWaylandView(renderObject, parent),
          impl_(impl),
          rec_(rec)
    {
    }

    void bufferCommitted(const QWaylandBufferRef& buffer, const QRegion& damage) override
    {
        QWaylandView::bufferCommitted(buffer, damage);
        if (impl_ && rec_) impl_->handleSurfaceSnapshot(rec_, buffer);
        // Release the client's wl_buffer immediately — we paint from our heap QImage copy only!
        discardCurrentBuffer();
    }

    void clearRecord() noexcept { rec_ = nullptr; }

private:
    Impl* impl_ = nullptr;
    ClientRecord* rec_ = nullptr;
};

// QWidget presenting the safely snapshotted `QImage` and forwarding input to `QWaylandSeat`.
class FormACompositor::Impl::SurfaceWidget final : public QWidget {
public:
    SurfaceWidget(Impl* impl, ClientRecord* rec) : QWidget(nullptr), impl_(impl), rec_(rec)
    {
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setAcceptDrops(false);  // Unconditional drop refusal [PRESENTATION-PROFILE.md §7.1]
        resize(kDefaultSurfaceSize);
        if (impl_ && impl_->hostTable && impl_->hostTable->refuse_view_drops) {
            impl_->hostTable->refuse_view_drops(impl_->hostTable->host_ctx, this);
        }
    }

    void clearRecord() noexcept { rec_ = nullptr; }

    void setSnapshot(const QImage& img)
    {
        snapshot_ = img;
        update();
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override
    {
        QPainter painter(this);
        if (snapshot_.isNull()) {
            painter.fillRect(rect(), Qt::transparent);
            return;
        }
        painter.drawImage(QPoint(0, 0), snapshot_);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        if (!rec_ || !rec_->toplevel) return;
        const QSize sz = event->size();
        if (sz.width() > 0 && sz.height() > 0) {
            rec_->toplevel->sendConfigure(sz, QList<QWaylandXdgToplevel::State>{QWaylandXdgToplevel::ActivatedState});
            if (impl_) impl_->flushLater();
        }
    }

    void focusInEvent(QFocusEvent* event) override
    {
        QWidget::focusInEvent(event);
        if (impl_ && rec_ && rec_->surface) impl_->giveKeyboard(rec_);
    }

    void focusOutEvent(QFocusEvent* event) override
    {
        QWidget::focusOutEvent(event);
        if (impl_ && rec_ && impl_->typedInto == rec_) impl_->giveKeyboard(nullptr);
    }

    void enterEvent(QEnterEvent* event) override
    {
        QWidget::enterEvent(event);
        // Also when the pointer does not move after it: a wheel scrolls only the view that has the pointer.
        movePointer(event->position(), heldForMove(QGuiApplication::keyboardModifiers()));
    }

    void leaveEvent(QEvent* event) override
    {
        QWidget::leaveEvent(event);
        // The window may lose the pointer while a button is held. The view keeps it, for its drag goes on outside. Qt
        // sends this again as the button is let go there, unless the widget has a native window.
        if (QGuiApplication::mouseButtons() == Qt::NoButton) takePointer();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        movePointer(event->position(), heldForMove(event->modifiers()));
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        movePointer(event->position(), event->modifiers());
        if (!impl_->trustedDialogOpen) setFocus(Qt::MouseFocusReason);
        // Whoever hears of the focus may have ended the view.
        if (!rec_ || !rec_->surface) return;
        impl_->giveKeyboard(rec_);
        seat->sendMousePressEvent(event->button());
        impl_->flushLater();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        movePointer(event->position(), event->modifiers());
        seat->sendMouseReleaseEvent(event->button());
        impl_->flushLater();
    }

    void wheelEvent(QWheelEvent* event) override
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        // Wayland's wheel says no place: the view scrolls what is where the last move ended.
        movePointer(event->position(), event->modifiers());
        if (seat->mouseFocus() != rec_->view) return;
        const std::uint32_t time = impl_->compositor->currentTimeMsecs();
        sendWheel(rec_->rawClient, time, WL_POINTER_AXIS_VERTICAL_SCROLL, event->angleDelta().y());
        sendWheel(rec_->rawClient, time, WL_POINTER_AXIS_HORIZONTAL_SCROLL, event->angleDelta().x());
        impl_->flushLater();
    }

    // Tab goes to the view, as a QQuickWidget gives it to its own. Qt would look for the embedder's next field first.
    bool focusNextPrevChild(bool /*next*/) override { return false; }

    void keyPressEvent(QKeyEvent* event) override { forwardKey(event); }

    void keyReleaseEvent(QKeyEvent* event) override { forwardKey(event); }

private:
    // A view that the person does not type into would learn when they type a capital elsewhere.
    Qt::KeyboardModifiers heldForMove(Qt::KeyboardModifiers held) const
    {
        return impl_ && rec_ && impl_->typedInto == rec_ ? held : Qt::KeyboardModifiers{};
    }

    void movePointer(const QPointF& pos, Qt::KeyboardModifiers held)
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        impl_->tellHeldKeys(rec_, held);
        seat->sendMouseMoveEvent(rec_->view, pos, pos);
        impl_->flushLater();
    }

    // Takes the pointer from the view, unless another view has it by now.
    void takePointer()
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat || seat->mouseFocus() != rec_->view) return;
        seat->setMouseFocus(nullptr);
        impl_->flushLater();
    }

    void forwardKey(QKeyEvent* event)
    {
        if (impl_ && rec_ && rec_->surface) impl_->giveKeyboard(rec_);
        if (!impl_ || !rec_ || impl_->typedInto != rec_) {
            event->ignore();
            return;
        }
        impl_->sendKey(*event);
        event->accept();
    }

    Impl* impl_ = nullptr;
    ClientRecord* rec_ = nullptr;
    QImage snapshot_;
};

// No view gets it while a trusted dialog is open.
void FormACompositor::Impl::giveKeyboard(ClientRecord* rec)
{
    if (trustedDialogOpen) rec = nullptr;
    if (typedInto == rec) return;
    if (typedInto != nullptr) {
        toEach(typedInto->rawClient, lcn_view_keyboard_v1_interface, [this](wl_resource* view) {
            for (const DownKey& down : downKeys) {
                lcn_view_keyboard_v1_send_key(
                    view, LCN_VIEW_KEYBOARD_V1_KEY_STATE_RELEASED, static_cast<std::uint32_t>(down.key), 0, "");
            }
            lcn_view_keyboard_v1_send_leave(view);
        });
    }
    // An accent waits for its letter in the view it was typed into only.
    downKeys.clear();
    composer.reset();
    typedInto = rec;
    if (rec != nullptr) {
        toEach(rec->rawClient, lcn_view_keyboard_v1_interface,
            [](wl_resource* view) { lcn_view_keyboard_v1_send_enter(view); });
    }
    flushLater();
}

void FormACompositor::Impl::sendKey(const QKeyEvent& event)
{
    const quint32 number = event.nativeScanCode();
    const auto down = std::find_if(downKeys.begin(), downKeys.end(),
        [&](const DownKey& d) { return number != 0 ? d.number == number : d.key == event.key(); });
    const bool wasDown = down != downKeys.end();
    const bool press = event.type() == QEvent::KeyPress;
    // A key that went down elsewhere is none of this view's business: it may be the last one of a password. The release
    // in every repeat is the platform's own; `repeated` says both.
    if (event.isAutoRepeat() ? !press || !wasDown : !press && !wasDown) return;

    QString text = event.text();
    if (press) {
        const Composer::Outcome outcome = composer.press(event.nativeVirtualKey(), &text);
        if (outcome == Composer::Outcome::Waits) return;
    }
    if (!press) {
        downKeys.erase(down);
    } else if (!wasDown) {
        downKeys.push_back({number, event.key()});
    }
    const std::uint32_t state = !press ? LCN_VIEW_KEYBOARD_V1_KEY_STATE_RELEASED
        : event.isAutoRepeat()         ? LCN_VIEW_KEYBOARD_V1_KEY_STATE_REPEATED
                                       : LCN_VIEW_KEYBOARD_V1_KEY_STATE_PRESSED;
    // As the platform said them. `QKeyEvent::modifiers` counts the key itself in, and does so again in the view.
    const std::uint32_t held = event.QInputEvent::modifiers().toInt();
    toEach(typedInto->rawClient, lcn_view_keyboard_v1_interface, [&](wl_resource* view) {
        lcn_view_keyboard_v1_send_key(
            view, state, static_cast<std::uint32_t>(event.key()), held, text.toUtf8().constData());
    });
    flushLater();
}

void FormACompositor::Impl::tellHeldKeys(ClientRecord* rec, Qt::KeyboardModifiers held)
{
    if (trustedDialogOpen) held = Qt::NoModifier;
    if (std::exchange(rec->heldAtPointer, held) == held) return;
    toEach(rec->rawClient, lcn_view_keyboard_v1_interface,
        [held](wl_resource* view) { lcn_view_keyboard_v1_send_modifiers(view, held.toInt()); });
}

void FormACompositor::Impl::handleSurfaceSnapshot(ClientRecord* rec, const QWaylandBufferRef& buffer)
{
    if (!rec || !buffer.hasContent() || !buffer.isSharedMemory()) return;
    wl_resource* res = buffer.wl_buffer();
    if (!res) return;
    wl_shm_buffer* shm = wl_shm_buffer_get(res);
    if (!shm) return;

    const std::int32_t w = wl_shm_buffer_get_width(shm);
    const std::int32_t h = wl_shm_buffer_get_height(shm);
    const std::int32_t stride = wl_shm_buffer_get_stride(shm);
    const std::uint32_t fmt = wl_shm_buffer_get_format(shm);
    if (w < 1 || h < 1 || w > kMaxSurfaceDim || h > kMaxSurfaceDim) return;
    const std::int64_t minRowBytes = static_cast<std::int64_t>(w) * 4;
    if (stride < minRowBytes || stride > kMaxSurfaceDim * 4) return;

    QImage::Format qFmt = QImage::Format_Invalid;
    if (fmt == WL_SHM_FORMAT_ARGB8888) {
        qFmt = QImage::Format_ARGB32_Premultiplied;
    } else if (fmt == WL_SHM_FORMAT_XRGB8888) {
        qFmt = QImage::Format_RGB32;
    } else {
        return;
    }

    QImage copy(w, h, qFmt);
    if (copy.isNull()) return;

    // [Q3-C1] Protect pixel copy with libwayland-server's SIGBUS guard so a hostile view calling
    // `ftruncate(unsealed_fd, 0)` maps a zero page and receives a Wayland protocol error instead
    // of killing the embedder process.
    wl_shm_buffer_begin_access(shm);
    const auto* src = static_cast<const uchar*>(wl_shm_buffer_get_data(shm));
    if (src != nullptr) {
        const auto rowBytes = static_cast<std::size_t>(w) * 4u;
        for (int y = 0; y < h; ++y) {
            std::memcpy(
                copy.scanLine(y), src + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride), rowBytes);
        }
    }
    wl_shm_buffer_end_access(shm);
    ++shmAccessCount;

    rec->lastFrame = copy;
    if (rec->widget) rec->widget->setSnapshot(copy);
    if (output) output->frameStarted();
    flushLater();
    const ViewKey key = rec->key;  // The record goes if a slot ends the view.
    emit owner->viewFrameUpdated(key.moduleName, key.instanceId);
}

void FormACompositor::Impl::cleanupRecordSurface(ClientRecord* rec, bool emitUnmounted)
{
    if (!rec) return;
    const bool hadSurface = rec->hasToplevel || rec->widget != nullptr;
    if (typedInto == rec) giveKeyboard(nullptr);
    if (rec->view) rec->view->clearRecord();
    if (rec->widget) rec->widget->clearRecord();
    removeLater(rec->widget.data());
    removeLater(rec->view.data());
    rec->view = nullptr;
    rec->widget = nullptr;
    rec->hasToplevel = false;
    rec->surface = nullptr;
    rec->xdgSurface = nullptr;
    rec->toplevel = nullptr;
    rec->lastFrame = QImage();
    if (rec->endedWhileMounting != nullptr) {
        *std::exchange(rec->endedWhileMounting, nullptr) = true;
    } else if (emitUnmounted && hadSurface) {
        const ViewKey key = rec->key;  // The record goes if a slot ends the view.
        emit owner->viewSurfaceUnmounted(key.moduleName, key.instanceId);
    }
}

// Not before the event loop goes on in which this is called, also if a slot opens another one until then. What ends may
// be in the middle of something: the widget of an event, the client of a request, its view of a frame.
void FormACompositor::Impl::removeLater(QObject* what)
{
    if (!what) return;
    remains.erase(std::remove(remains.begin(), remains.end(), nullptr), remains.end());
    remains.emplace_back(what);
    what->deleteLater();
}

void FormACompositor::Impl::removeRemains()
{
    for (const auto& left : std::exchange(remains, {})) delete left.data();
}

void FormACompositor::Impl::handleToplevelCreated(QWaylandXdgToplevel* toplevel, QWaylandXdgSurface* xdgSurface)
{
    if (!toplevel || !xdgSurface) return;
    QWaylandSurface* surface = xdgSurface->surface();
    QWaylandClient* qClient = surface ? surface->client() : nullptr;
    wl_client* rawClient = qClient ? qClient->client() : nullptr;

    auto it = clientsByRaw.find(rawClient);
    if (rawClient == nullptr || it == clientsByRaw.end() || it.value() == nullptr) {
        // Unknown client -> refuse immediately [PRESENTATION-PROFILE.md §4].
        ++rejectedUnknownClientToplevelCount;
        toplevel->sendClose();
        emit owner->unknownClientToplevelRejected();
        return;
    }

    ClientRecord* rec = it.value();
    if (rec->hasToplevel) {
        // Second toplevel from an already-mounted view -> refuse immediately [§4 l.153-154, §7.1].
        ++rejectedToplevelCount;
        toplevel->sendClose();
        const ViewKey key = rec->key;  // The record goes if a slot ends the view.
        emit owner->extraToplevelRejected(key.moduleName, key.instanceId);
        return;
    }

    rec->hasToplevel = true;
    rec->surface = surface;
    rec->xdgSurface = xdgSurface;
    rec->toplevel = toplevel;

    auto* widget = new SurfaceWidget(this, rec);
    auto* view = new SurfaceView(this, rec, widget, compositor.get());
    view->setSurface(surface);
    if (output) view->setOutput(output.get());
    view->setPrimary();
    rec->widget = widget;
    rec->view = view;

    const QSize initSize = widget->size().isEmpty() ? kDefaultSurfaceSize : widget->size();
    toplevel->sendConfigure(initSize, QList<QWaylandXdgToplevel::State>{QWaylandXdgToplevel::ActivatedState});

    QObject::connect(surface, &QWaylandSurface::surfaceDestroyed, owner, [this, rawClient]() {
        auto found = clientsByRaw.find(rawClient);
        if (found != clientsByRaw.end() && found.value()) {
            cleanupRecordSurface(found.value(), true);
        }
    });

    const ViewKey key = rec->key;  // The record goes if a slot ends the view.
    bool ended = false;
    rec->endedWhileMounting = &ended;
    emit owner->viewSurfaceMounted(key.moduleName, key.instanceId, widget);
    // Every slot hears of the mount before any hears of the end.
    if (ended) {
        emit owner->viewSurfaceUnmounted(key.moduleName, key.instanceId);
    } else {
        rec->endedWhileMounting = nullptr;
    }
}

void FormACompositor::Impl::handlePopupCreated(QWaylandXdgPopup* popup, QWaylandXdgSurface* /*xdgSurface*/)
{
    // Form A grants one top-level surface; unmanaged popups are dismissed cleanly.
    if (popup) popup->sendPopupDone();
}

void FormACompositor::Impl::handleClientDestroyed(wl_client* rawClient)
{
    auto it = clientsByRaw.find(rawClient);
    if (it == clientsByRaw.end()) return;
    ClientRecord* rec = it.value();
    clientsByRaw.erase(it);
    if (!rec) return;
    rec->rawClient = nullptr;

    // Out of the list first: a slot may end the view, or attach its next one.
    const auto taken = clientsByKey.extract(rec->key);
    cleanupRecordSurface(rec, true);
}

FormACompositor::FormACompositor(const lcn_trusted_qt_host_v1_t* hostTable, QObject* parent)
    : QObject(parent),
      d_(std::make_unique<Impl>())
{
    // Ensure QSignalSpy / queued signals can carry QWidget* cleanly.
    qRegisterMetaType<QWidget*>("QWidget*");
    d_->owner = this;
    d_->hostTable = hostTable;
    if (d_->hostTable && d_->hostTable->register_trusted_dialog_observer) {
        if (d_->hostTable->register_trusted_dialog_observer(d_->hostTable->host_ctx, &Impl::trustedDialogObserver, this)
            == 0) {
            d_->observerRegistered = true;
        }
    }
}

FormACompositor::~FormACompositor()
{
    if (d_->observerRegistered && d_->hostTable && d_->hostTable->register_trusted_dialog_observer) {
        d_->hostTable->register_trusted_dialog_observer(d_->hostTable->host_ctx, nullptr, nullptr);
        d_->observerRegistered = false;
    }

    // Tear down all attached clients before destroying QWaylandCompositor.
    while (!d_->clientsByKey.empty()) {
        const ViewKey key = d_->clientsByKey.begin()->first;
        detachClient(key.moduleName, key.instanceId);
    }
    d_->removeRemains();

    d_->xdgShell.reset();
    d_->output.reset();
    d_->compositor.reset();
}

bool FormACompositor::start(QString* errOut)
{
    if (d_->running) return true;

    if (!keepKeysAsTheDesktopSaysThem()) {
        if (errOut) {
            *errOut = QStringLiteral(
                "something else in this program, such as another QWaylandCompositor, changes the keys that are typed: "
                "start FormACompositor before it");
        }
        return false;
    }

    EphemeralWaylandSocketGuard sockGuard;
    if (!sockGuard.enter(errOut)) return false;

    d_->compositor = std::make_unique<ViewCompositor>();
    d_->compositor->setUseHardwareIntegrationExtension(false);
    // [Q3-R3] Absolute socket path bypasses `getenv("XDG_RUNTIME_DIR")` in libwayland-server
    // without mutating process-global `environ`.
    d_->compositor->setSocketName(QByteArray::fromStdString(sockGuard.socketPath()));
    d_->compositor->create();
    sockGuard.cleanup();

    if (!d_->compositor->display()) {
        d_->compositor.reset();
        if (errOut) *errOut = QStringLiteral("QWaylandCompositor failed to create wl_display");
        return false;
    }

    // Install strict 7-global allowlist before any client attaches [PRESENTATION-PROFILE.md §4].
    wl_display_set_global_filter(d_->compositor->display(), &waylandGlobalFilter, d_.get());
    if (wl_global_create(d_->compositor->display(), &lcn_view_keyboard_v1_interface, 1, nullptr, &bindViewKeyboard)
        == nullptr) {
        d_->compositor.reset();
        if (errOut) *errOut = QStringLiteral("no memory for the views' keyboard");
        return false;
    }

    d_->output = std::make_unique<QWaylandOutput>(d_->compositor.get(), nullptr);
    const QWaylandOutputMode mode(QSize(1920, 1080), 60000);
    d_->output->addMode(mode, true);
    d_->output->setCurrentMode(mode);
    d_->output->setScaleFactor(1);
    d_->compositor->setDefaultOutput(d_->output.get());

    d_->xdgShell = std::make_unique<QWaylandXdgShell>(d_->compositor.get());
    QObject::connect(d_->xdgShell.get(), &QWaylandXdgShell::toplevelCreated, this,
        [this](QWaylandXdgToplevel* toplevel, QWaylandXdgSurface* xdgSurface) {
            d_->handleToplevelCreated(toplevel, xdgSurface);
        });
    QObject::connect(d_->xdgShell.get(), &QWaylandXdgShell::popupCreated, this,
        [this](QWaylandXdgPopup* popup, QWaylandXdgSurface* xdgSurface) { d_->handlePopupCreated(popup, xdgSurface); });
    QObject::connect(d_->xdgShell.get(), &QWaylandXdgShell::pong, this, [this](uint serial) {
        auto it = d_->pendingPings.find(serial);
        if (it == d_->pendingPings.end()) return;
        const QString mod = it.value().moduleName;
        const QString inst = it.value().instanceId;
        d_->pendingPings.erase(it);
        emit xdgPongReceived(mod, inst, serial);
    });

    d_->running = true;
    return true;
}

bool FormACompositor::isRunning() const noexcept { return d_->running; }

lcn::qt_host::ScopedFd FormACompositor::attachClient(
    const QString& moduleName, const QString& instanceId, QString* errOut)
{
    if (!d_->running || !d_->compositor || !d_->compositor->display()) {
        if (errOut) *errOut = QStringLiteral("compositor is not running");
        return {};
    }
    if (moduleName.isEmpty() || instanceId.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("empty moduleName or instanceId");
        return {};
    }

    const ViewKey key{moduleName, instanceId};
    if (d_->clientsByKey.find(key) != d_->clientsByKey.end()) {
        detachClient(moduleName, instanceId);
    }

    int sv[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        if (errOut) *errOut = QStringLiteral("socketpair failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return {};
    }

    // wl_client_create takes ownership of sv[0] on success.
    wl_client* rawClient = wl_client_create(d_->compositor->display(), sv[0]);
    if (!rawClient) {
        ::close(sv[0]);
        ::close(sv[1]);
        if (errOut) *errOut = QStringLiteral("wl_client_create failed");
        return {};
    }

    QWaylandClient* qClient = QWaylandClient::fromWlClient(d_->compositor.get(), rawClient);
    auto rec = std::make_unique<Impl::ClientRecord>();
    rec->key = key;
    rec->rawClient = rawClient;
    rec->qClient = qClient;

    Impl::ClientRecord* rawPtr = rec.get();
    d_->clientsByKey.emplace(key, std::move(rec));
    d_->clientsByRaw.insert(rawClient, rawPtr);

    if (qClient) {
        QObject::connect(
            qClient, &QObject::destroyed, this, [this, rawClient]() { d_->handleClientDestroyed(rawClient); });
    }

    return lcn::qt_host::ScopedFd(sv[1]);
}

void FormACompositor::detachClient(const QString& moduleName, const QString& instanceId)
{
    const ViewKey key{moduleName, instanceId};
    auto it = d_->clientsByKey.find(key);
    if (it == d_->clientsByKey.end()) return;

    std::unique_ptr<Impl::ClientRecord> rec = std::move(it->second);
    d_->clientsByKey.erase(it);
    if (rec->rawClient) d_->clientsByRaw.remove(rec->rawClient);

    // Prune any pending xdg pings for this view.
    for (auto pit = d_->pendingPings.begin(); pit != d_->pendingPings.end();) {
        if (pit.value().moduleName == moduleName && pit.value().instanceId == instanceId) {
            pit = d_->pendingPings.erase(pit);
        } else {
            ++pit;
        }
    }

    d_->cleanupRecordSurface(rec.get(), true);
    if (rec->qClient) d_->removeLater(new ClientEnd(rec->qClient));
}

QWidget* FormACompositor::surfaceWidget(const QString& moduleName, const QString& instanceId) const
{
    const auto it = d_->clientsByKey.find(ViewKey{moduleName, instanceId});
    if (it == d_->clientsByKey.end() || !it->second) return nullptr;
    return it->second->widget.data();
}

QImage FormACompositor::lastFrame(const QString& moduleName, const QString& instanceId) const
{
    const auto it = d_->clientsByKey.find(ViewKey{moduleName, instanceId});
    if (it == d_->clientsByKey.end() || !it->second) return {};
    return it->second->lastFrame;
}

std::uint32_t FormACompositor::pingClient(const QString& moduleName, const QString& instanceId)
{
    if (!d_->running || !d_->xdgShell) return 0;
    const auto it = d_->clientsByKey.find(ViewKey{moduleName, instanceId});
    if (it == d_->clientsByKey.end() || !it->second || !it->second->qClient) return 0;
    if (!it->second->hasToplevel) return 0;

    const std::uint32_t serial = d_->xdgShell->ping(it->second->qClient);
    if (serial != 0) {
        d_->pendingPings.insert(serial, ViewKey{moduleName, instanceId});
        d_->flushLater();
    }
    return serial;
}

void FormACompositor::setTrustedDialogOpen(bool open)
{
    if (d_->trustedDialogOpen == open) return;
    d_->trustedDialogOpen = open;
    if (open) d_->giveKeyboard(nullptr);
}

bool FormACompositor::isTrustedDialogOpen() const noexcept { return d_->trustedDialogOpen; }

wl_display* FormACompositor::wlDisplay() const { return d_->compositor ? d_->compositor->display() : nullptr; }

QWaylandSeat* FormACompositor::defaultSeat() const { return d_->compositor ? d_->compositor->defaultSeat() : nullptr; }

int FormACompositor::rejectedToplevelCount() const noexcept { return d_->rejectedToplevelCount; }

int FormACompositor::rejectedUnknownClientToplevelCount() const noexcept
{
    return d_->rejectedUnknownClientToplevelCount;
}

int FormACompositor::shmAccessCount() const noexcept { return d_->shmAccessCount; }

}  // namespace lcn::qt::embed
