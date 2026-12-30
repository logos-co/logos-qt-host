#include "lcn/qt/embed/FormACompositor.hpp"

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

#include <QtWaylandCompositor/QWaylandBufferRef>
#include <QtWaylandCompositor/QWaylandClient>
#include <QtWaylandCompositor/QWaylandCompositor>
#include <QtWaylandCompositor/QWaylandOutput>
#include <QtWaylandCompositor/QWaylandOutputMode>
#include <QtWaylandCompositor/QWaylandSeat>
#include <QtWaylandCompositor/QWaylandSurface>
#include <QtWaylandCompositor/QWaylandView>
#include <QtWaylandCompositor/QWaylandXdgShell>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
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

// Strict 6-global allowlist [PRESENTATION-PROFILE.md §4 l.150-152, Q3-C1/NC2]:
// NO wl_data_device_manager (clipboard/DnD), NO primary selection, NO screencopy, NO dmabuf,
// NO private Qt globals.
bool isAllowedWaylandGlobal(const char* ifaceName)
{
    if (!ifaceName) return false;
    return std::strcmp(ifaceName, "wl_compositor") == 0 || std::strcmp(ifaceName, "wl_subcompositor") == 0
        || std::strcmp(ifaceName, "wl_shm") == 0 || std::strcmp(ifaceName, "wl_seat") == 0
        || std::strcmp(ifaceName, "wl_output") == 0 || std::strcmp(ifaceName, "xdg_wm_base") == 0;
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

// Sends a turn of the wheel to a client in Wayland's unit, 10 for a notch of 120, and with its fraction.
// `WaylandViewSurface::handlePointerAxis` makes eighths of a degree of it again. `QWaylandPointer` would cut it to a
// whole number, and a Flickable goes further by fewer and larger turns.
void sendWheel(wl_client* client, std::uint32_t time, std::uint32_t axis, int turn)
{
    struct Turn {
        std::uint32_t time;
        std::uint32_t axis;
        wl_fixed_t value;
    } wheel{time, axis, wl_fixed_from_double(-turn / 12.0)};
    if (client == nullptr || turn == 0) return;
    wl_client_for_each_resource(
        client,
        [](wl_resource* resource, void* data) {
            const auto* w = static_cast<const Turn*>(data);
            if (std::strcmp(wl_resource_get_class(resource), wl_pointer_interface.name) == 0) {
                wl_pointer_send_axis(resource, w->time, w->axis, w->value);
            }
            return WL_ITERATOR_CONTINUE;
        },
        &wheel);
}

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
    void enforceTrustedDialogFocus();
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
        if (!impl_ || !rec_ || !rec_->surface || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        if (impl_->trustedDialogOpen) {
            seat->setKeyboardFocus(nullptr);
            impl_->flushLater();
            return;
        }
        seat->setKeyboardFocus(rec_->surface);
        impl_->flushLater();
    }

    void focusOutEvent(QFocusEvent* event) override
    {
        QWidget::focusOutEvent(event);
        if (!impl_ || !rec_ || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (seat && seat->keyboardFocus() == rec_->surface) {
            seat->setKeyboardFocus(nullptr);
            impl_->flushLater();
        }
    }

    void enterEvent(QEnterEvent* event) override
    {
        QWidget::enterEvent(event);
        // Also when the pointer does not move after it: a wheel scrolls only the view that has the pointer.
        movePointer(event->position());
    }

    void leaveEvent(QEvent* event) override
    {
        QWidget::leaveEvent(event);
        // The window may lose the pointer while a button is held. The view keeps it, for its drag goes on outside. Qt
        // sends this again as the button is let go there, unless the widget has a native window.
        if (QGuiApplication::mouseButtons() == Qt::NoButton) takePointer();
    }

    void mouseMoveEvent(QMouseEvent* event) override { movePointer(event->position()); }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        const QPointF pos = event->position();
        seat->sendMouseMoveEvent(rec_->view, pos, pos);
        impl_->flushLater();
        if (!impl_->trustedDialogOpen && rec_->surface) {
            setFocus(Qt::MouseFocusReason);
            // Whoever hears of the focus may have ended the view.
            if (!rec_ || !rec_->surface) return;
            seat->setKeyboardFocus(rec_->surface);
        } else if (impl_->trustedDialogOpen) {
            seat->setKeyboardFocus(nullptr);
        }
        seat->sendMousePressEvent(event->button());
        impl_->flushLater();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        const QPointF pos = event->position();
        seat->sendMouseMoveEvent(rec_->view, pos, pos);
        impl_->flushLater();
        seat->sendMouseReleaseEvent(event->button());
        impl_->flushLater();
    }

    void wheelEvent(QWheelEvent* event) override
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
        // Wayland's wheel says no place: the view scrolls what is where the last move ended.
        movePointer(event->position());
        if (seat->mouseFocus() != rec_->view) return;
        const std::uint32_t time = impl_->compositor->currentTimeMsecs();
        sendWheel(rec_->rawClient, time, WL_POINTER_AXIS_VERTICAL_SCROLL, event->angleDelta().y());
        sendWheel(rec_->rawClient, time, WL_POINTER_AXIS_HORIZONTAL_SCROLL, event->angleDelta().x());
        impl_->flushLater();
    }

    void keyPressEvent(QKeyEvent* event) override { forwardKey(event, true); }

    void keyReleaseEvent(QKeyEvent* event) override { forwardKey(event, false); }

private:
    void movePointer(const QPointF& pos)
    {
        if (!impl_ || !rec_ || !rec_->view || !impl_->compositor) return;
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) return;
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

    void forwardKey(QKeyEvent* event, bool pressed)
    {
        if (!impl_ || !rec_ || !rec_->surface || !impl_->compositor) {
            event->ignore();
            return;
        }
        QWaylandSeat* seat = impl_->compositor->defaultSeat();
        if (!seat) {
            event->ignore();
            return;
        }
        if (impl_->trustedDialogOpen) {
            seat->setKeyboardFocus(nullptr);
            impl_->flushLater();
            event->ignore();
            return;
        }
        if (seat->keyboardFocus() != rec_->surface) {
            seat->setKeyboardFocus(rec_->surface);
        }
        if (event->nativeScanCode() != 0) {
            seat->sendFullKeyEvent(event);
        } else {
            const bool needShift = (event->modifiers() & Qt::ShiftModifier) != 0 && event->key() != Qt::Key_Shift;
            if (pressed && needShift) seat->sendKeyEvent(Qt::Key_Shift, true);
            seat->sendKeyEvent(event->key(), pressed);
            if (!pressed && needShift) seat->sendKeyEvent(Qt::Key_Shift, false);
        }
        impl_->flushLater();
        event->accept();
    }

    Impl* impl_ = nullptr;
    ClientRecord* rec_ = nullptr;
    QImage snapshot_;
};

void FormACompositor::Impl::enforceTrustedDialogFocus()
{
    if (!trustedDialogOpen || !compositor) return;
    if (QWaylandSeat* seat = compositor->defaultSeat()) {
        if (seat->keyboardFocus() != nullptr) {
            seat->setKeyboardFocus(nullptr);
            flushLater();
        }
    }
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
    if (compositor && compositor->defaultSeat() && rec->surface
        && compositor->defaultSeat()->keyboardFocus() == rec->surface) {
        compositor->defaultSeat()->setKeyboardFocus(nullptr);
    }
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

    EphemeralWaylandSocketGuard sockGuard;
    if (!sockGuard.enter(errOut)) return false;

    d_->compositor = std::make_unique<QWaylandCompositor>();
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

    // Install strict 6-global allowlist before any client attaches [PRESENTATION-PROFILE.md §4].
    wl_display_set_global_filter(d_->compositor->display(), &waylandGlobalFilter, d_.get());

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

    if (QWaylandSeat* seat = d_->compositor->defaultSeat()) {
        QObject::connect(seat, &QWaylandSeat::keyboardFocusChanged, this,
            [this](QWaylandSurface* newSurface, QWaylandSurface* /*oldSurface*/) {
                if (d_->trustedDialogOpen && newSurface != nullptr) {
                    d_->enforceTrustedDialogFocus();
                }
            });
    }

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
    if (open) d_->enforceTrustedDialogFocus();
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
