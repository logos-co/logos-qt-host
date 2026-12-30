// tst_form_a_compositor.cpp: tests FormACompositor security invariants:
//   - Socketless startup (zero files in XDG_RUNTIME_DIR)
//   - Strict 7-global allowlist (NC2: no clipboard/DnD wl_data_device_manager, screencopy, dmabuf), and no request
//     in the one that is ours [G1484]
//   - First-toplevel-only & unknown client refusal (NC3)
//   - Each frame of a view is answered once, however many come together
//   - Hostile wl_shm ftruncate(unsealed_fd, 0) SIGBUS immunity (Q3-C1, NC7)
//   - Trusted-dialog keyboard focus revocation via hostTable observer & direct API (Q3-C4, NC4)
//   - A view hears the keys of its own focus only, and none that went down elsewhere [G1484]
//   - A key typed into the program's own window stays as the desktop gave it, or it does not start [G1484]

#include "lcn/qt/embed/FormACompositor.hpp"
#include "lcn-view-keyboard-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <QApplication>
#include <QDir>
#include <QKeyEvent>
#include <QLineEdit>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QWidget>
#include <QtTest/QtTest>

#include <qpa/qwindowsysteminterface.h>
#include <qpa/qwindowsysteminterface_p.h>

#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace lcn::qt::embed;
using namespace lcn::qt_host;

namespace {

struct RawClientState {
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    lcn_view_keyboard_v1* keyboard = nullptr;
    wl_seat* seat = nullptr;
    xdg_wm_base* wmBase = nullptr;
    std::set<std::string> globals;
    std::atomic<int> closeCount{0};
    std::atomic<int> keyPressCount{0};
    std::atomic<bool> hasKeyboard{false};
    QStringList heard;  // By the keyboard. Read it only where the client has no thread.
    std::atomic<bool> configured{false};
};

void onKbEnter(void* data, lcn_view_keyboard_v1*)
{
    auto* st = static_cast<RawClientState*>(data);
    st->hasKeyboard.store(true);
    st->heard.append(QStringLiteral("enter"));
}
void onKbLeave(void* data, lcn_view_keyboard_v1*)
{
    auto* st = static_cast<RawClientState*>(data);
    st->hasKeyboard.store(false);
    st->heard.append(QStringLiteral("leave"));
}
void onKbModifiers(void* data, lcn_view_keyboard_v1*, std::uint32_t held)
{
    static_cast<RawClientState*>(data)->heard.append(QStringLiteral("held %1").arg(held));
}
void onKbKey(void* data, lcn_view_keyboard_v1*, std::uint32_t state, std::uint32_t key, std::uint32_t, const char* text)
{
    auto* st = static_cast<RawClientState*>(data);
    static const QStringList states{QStringLiteral("up"), QStringLiteral("down"), QStringLiteral("again")};
    if (state == LCN_VIEW_KEYBOARD_V1_KEY_STATE_PRESSED) st->keyPressCount.fetch_add(1);
    st->heard.append(
        QStringLiteral("%1 %2 %3").arg(states.at(static_cast<int>(state)), QChar(key), QString::fromUtf8(text)));
}
const lcn_view_keyboard_v1_listener kKbListener = {onKbEnter, onKbLeave, onKbModifiers, onKbKey};

// Wayland's own keyboard, which no view gets [G1484].
template <typename... Said> void onSeatKeyboard(void* data, wl_keyboard*, Said...)
{
    static_cast<RawClientState*>(data)->heard.append(QStringLiteral("something by wl_keyboard"));
}
const wl_keyboard_listener kSeatKeyboardListener
    = {onSeatKeyboard, onSeatKeyboard, onSeatKeyboard, onSeatKeyboard, onSeatKeyboard, onSeatKeyboard};


void onRegistryGlobal(
    void* data, wl_registry* reg, std::uint32_t name, const char* iface, std::uint32_t version)
{
    auto* st = static_cast<RawClientState*>(data);
    st->globals.insert(iface);
    if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
        st->compositor = static_cast<wl_compositor*>(wl_registry_bind(reg, name, &wl_compositor_interface, 1));
    } else if (std::strcmp(iface, wl_shm_interface.name) == 0) {
        st->shm = static_cast<wl_shm*>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
    } else if (std::strcmp(iface, lcn_view_keyboard_v1_interface.name) == 0) {
        st->keyboard
            = static_cast<lcn_view_keyboard_v1*>(wl_registry_bind(reg, name, &lcn_view_keyboard_v1_interface, version));
        lcn_view_keyboard_v1_add_listener(st->keyboard, &kKbListener, st);
    } else if (std::strcmp(iface, wl_seat_interface.name) == 0) {
        st->seat = static_cast<wl_seat*>(
            wl_registry_bind(reg, name, &wl_seat_interface, std::min<std::uint32_t>(version, 5)));
    } else if (std::strcmp(iface, xdg_wm_base_interface.name) == 0) {
        st->wmBase = static_cast<xdg_wm_base*>(wl_registry_bind(reg, name, &xdg_wm_base_interface, 1));
    }
}

void onRegistryRemove(void*, wl_registry*, std::uint32_t) {}

const wl_registry_listener kRegListener = {onRegistryGlobal, onRegistryRemove};

void onWmPing(void*, xdg_wm_base* base, std::uint32_t serial) { xdg_wm_base_pong(base, serial); }
const xdg_wm_base_listener kWmListener = {onWmPing};

void onXdgSurfaceConfigure(void* data, xdg_surface* surf, std::uint32_t serial)
{
    xdg_surface_ack_configure(surf, serial);
    if (data) static_cast<RawClientState*>(data)->configured.store(true);
}
const xdg_surface_listener kXdgSurfListener = {onXdgSurfaceConfigure};

void onToplevelConfigure(void*, xdg_toplevel*, std::int32_t, std::int32_t, wl_array*) {}
void onToplevelClose(void* data, xdg_toplevel*)
{
    if (data) static_cast<RawClientState*>(data)->closeCount.fetch_add(1);
}
const xdg_toplevel_listener kToplevelListener = []() {
    xdg_toplevel_listener l{};
    l.configure = onToplevelConfigure;
    l.close = onToplevelClose;
    return l;
}();

void pumpClientDisplayOnce(wl_display* dpy, int timeoutMs)
{
    while (wl_display_prepare_read(dpy) != 0) {
        if (wl_display_dispatch_pending(dpy) < 0) return;
    }
    wl_display_flush(dpy);
    struct pollfd pfd{};
    pfd.fd = wl_display_get_fd(dpy);
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, timeoutMs) > 0) {
        wl_display_read_events(dpy);
        wl_display_dispatch_pending(dpy);
    } else {
        wl_display_cancel_read(dpy);
    }
}

void onFrameDone(void* data, wl_callback* callback, std::uint32_t)
{
    ++*static_cast<int*>(data);
    wl_callback_destroy(callback);
}
const wl_callback_listener kFrameListener = {onFrameDone};

// A view without a thread: it and the compositor take turns in `until`, so what it asks for in between arrives at once.
struct RawView {
    RawClientState st;
    wl_display* dpy = nullptr;
    wl_surface* surface = nullptr;
    wl_buffer* buffer = nullptr;
    int framesDone = 0;

    explicit RawView(ScopedFd fd) : dpy(wl_display_connect_to_fd(fd.release())) {}
    ~RawView() { wl_display_disconnect(dpy); }
    RawView(const RawView&) = delete;
    RawView& operator=(const RawView&) = delete;

    template <typename Done> bool until(Done done)
    {
        return QTest::qWaitFor([&] {
            pumpClientDisplayOnce(dpy, 0);
            return done();
        });
    }

    void askForWindow()
    {
        surface = wl_compositor_create_surface(st.compositor);
        xdg_surface* xs = xdg_wm_base_get_xdg_surface(st.wmBase, surface);
        xdg_surface_add_listener(xs, &kXdgSurfListener, &st);
        xdg_toplevel_add_listener(xdg_surface_get_toplevel(xs), &kToplevelListener, &st);
        wl_surface_commit(surface);
    }

    bool open()
    {
        wl_registry_add_listener(wl_display_get_registry(dpy), &kRegListener, &st);
        if (!until([this] { return st.compositor && st.shm && st.wmBase; })) return false;
        const int fd = ::memfd_create("view-shm", MFD_CLOEXEC);
        if (fd < 0 || ::ftruncate(fd, 32 * 32 * 4) != 0) return false;
        buffer = wl_shm_pool_create_buffer(
            wl_shm_create_pool(st.shm, fd, 32 * 32 * 4), 0, 32, 32, 32 * 4, WL_SHM_FORMAT_ARGB8888);
        ::close(fd);
        askForWindow();
        return until([this] { return st.configured.load(); });
    }

    void showFrame()
    {
        wl_surface_attach(surface, buffer, 0, 0);
        wl_surface_damage(surface, 0, 0, 32, 32);
        wl_callback_add_listener(wl_surface_frame(surface), &kFrameListener, &framesDone);
        wl_surface_commit(surface);
    }
};

struct ScopedThreadStop {
    std::atomic<bool>& stop;
    std::thread& t;
    ~ScopedThreadStop()
    {
        stop.store(true);
        if (t.joinable()) t.join();
    }
};

void pumpEventsMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QTest::qWait(5);
    }
}

struct MockHostTable {
    lcn_trusted_qt_host_v1_t table{};
    lcn_trusted_dialog_observer_fn observer = nullptr;
    void* observerUser = nullptr;
    int refuseDropsCalls = 0;

    MockHostTable()
    {
        table.size = sizeof(lcn_trusted_qt_host_v1_t);
        table.version = LCN_TRUSTED_QT_HOST_VERSION;
        table.host_ctx = this;
        table.refuse_view_drops = [](void* ctx, void* /*qobj*/) {
            ++static_cast<MockHostTable*>(ctx)->refuseDropsCalls;
        };
        table.register_trusted_dialog_observer = [](void* ctx, lcn_trusted_dialog_observer_fn fn, void* user) -> int {
            auto* self = static_cast<MockHostTable*>(ctx);
            self->observer = fn;
            self->observerUser = user;
            return 0;
        };
    }

    void notifyTrustedDialog(bool open) const
    {
        if (observer) observer(observerUser, open ? 1 : 0);
    }
};

}  // namespace

class TestFormACompositor final : public QObject {
    Q_OBJECT

private slots:
    void socketlessAndGlobalFilter();
    void firstToplevelOnlyAndUnknownClient();
    void viewEndedAsItsSecondWindowIsRefused();
    void everyFrameIsAnsweredOnce();
    void hostileWlShmFtruncateDoesNotSigbus();
    void trustedDialogFocusRevocation();
    void aViewHearsTheKeysOfItsOwnFocusOnly();
    void theProgramsOwnKeysStayAsTyped();
    void somethingElseThatChangesTheKeysIsRefused();
};

void TestFormACompositor::socketlessAndGlobalFilter()
{
    QTemporaryDir xdgDir;
    QVERIFY(xdgDir.isValid());
    qputenv("XDG_RUNTIME_DIR", xdgDir.path().toUtf8());

    FormACompositor comp;
    QString err;
    QVERIFY2(comp.start(&err), qPrintable(err));

    // [Q3-R3] XDG_RUNTIME_DIR must be completely untouched AND ZERO files created inside it!
    QCOMPARE(qEnvironmentVariable("XDG_RUNTIME_DIR"), xdgDir.path());
    const QStringList entries = QDir(xdgDir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
    QVERIFY2(entries.isEmpty(), qPrintable(QStringLiteral("unexpected files in XDG_RUNTIME_DIR: %1").arg(entries.join(','))));

    // Also verify start() succeeds cleanly when XDG_RUNTIME_DIR is completely UNSET [Q3-R3].
    {
        qunsetenv("XDG_RUNTIME_DIR");
        FormACompositor unsetComp;
        QString unsetErr;
        QVERIFY2(unsetComp.start(&unsetErr), qPrintable(unsetErr));
        QVERIFY(!qEnvironmentVariableIsSet("XDG_RUNTIME_DIR"));
        qputenv("XDG_RUNTIME_DIR", xdgDir.path().toUtf8());
    }

    ScopedFd clientFd = comp.attachClient(QStringLiteral("mod_a"), QStringLiteral("inst_1"), &err);
    QVERIFY2(clientFd.valid(), qPrintable(err));

    RawClientState st;
    std::atomic<bool> done{false};
    int fdRaw = clientFd.release();
    std::thread clientThread([&]() {
        wl_display* dpy = wl_display_connect_to_fd(fdRaw);
        if (!dpy) {
            ::close(fdRaw);
            done.store(true);
            return;
        }
        wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kRegListener, &st);
        wl_display_roundtrip(dpy);
        if (st.keyboard) lcn_view_keyboard_v1_destroy(st.keyboard);
        wl_registry_destroy(reg);
        wl_display_disconnect(dpy);
        done.store(true);
    });

    while (!done.load()) pumpEventsMs(10);
    clientThread.join();

    // Strict 7-global allowlist [PRESENTATION-PROFILE.md §4, NC2].
    const std::set<std::string> allowed = {"wl_compositor", "wl_subcompositor", "wl_shm", "wl_seat", "wl_output",
        "xdg_wm_base", "lcn_view_keyboard_v1"};
    QVERIFY(!st.globals.empty());
    for (const std::string& g : st.globals) {
        QVERIFY2(allowed.count(g) == 1, ("unexpected Wayland global advertised: " + g).c_str());
    }
    QVERIFY(st.globals.count("wl_compositor") == 1);
    QVERIFY(st.globals.count("wl_shm") == 1);
    QVERIFY(st.globals.count("wl_seat") == 1);
    QVERIFY(st.globals.count("xdg_wm_base") == 1);
    QVERIFY(st.globals.count("wl_data_device_manager") == 0);
    // Ours is there to tell a view something. A request in it would be one more way into the embedder: the owner's
    // decision, not a slip [G1484].
    QVERIFY(st.globals.count("lcn_view_keyboard_v1") == 1);
    QCOMPARE(lcn_view_keyboard_v1_interface.method_count, 0);
}

void TestFormACompositor::firstToplevelOnlyAndUnknownClient()
{
    FormACompositor comp;
    QVERIFY(comp.start());

    QSignalSpy mountedSpy(&comp, &FormACompositor::viewSurfaceMounted);
    QSignalSpy extraSpy(&comp, &FormACompositor::extraToplevelRejected);
    QSignalSpy unknownSpy(&comp, &FormACompositor::unknownClientToplevelRejected);

    // 1. Registered client creates TWO xdg_toplevels -> 1st mounted, 2nd rejected & sent close (NC3).
    ScopedFd clientFd = comp.attachClient(QStringLiteral("mod_a"), QStringLiteral("inst_1"));
    QVERIFY(clientFd.valid());
    RawClientState st;
    std::atomic<bool> stop{false};
    int fdRaw = clientFd.release();
    std::thread t1([&]() {
        wl_display* dpy = wl_display_connect_to_fd(fdRaw);
        wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kRegListener, &st);
        wl_display_roundtrip(dpy);
        xdg_wm_base_add_listener(st.wmBase, &kWmListener, nullptr);

        wl_surface* s1 = wl_compositor_create_surface(st.compositor);
        xdg_surface* xs1 = xdg_wm_base_get_xdg_surface(st.wmBase, s1);
        xdg_surface_add_listener(xs1, &kXdgSurfListener, &st);
        xdg_toplevel* tl1 = xdg_surface_get_toplevel(xs1);
        xdg_toplevel_add_listener(tl1, &kToplevelListener, &st);
        wl_surface_commit(s1);
        wl_display_roundtrip(dpy);

        // Second toplevel from same client: MUST be rejected!
        wl_surface* s2 = wl_compositor_create_surface(st.compositor);
        xdg_surface* xs2 = xdg_wm_base_get_xdg_surface(st.wmBase, s2);
        xdg_surface_add_listener(xs2, &kXdgSurfListener, nullptr);
        xdg_toplevel* tl2 = xdg_surface_get_toplevel(xs2);
        xdg_toplevel_add_listener(tl2, &kToplevelListener, &st);
        wl_surface_commit(s2);
        wl_display_roundtrip(dpy);

        while (!stop.load()) {
            pumpClientDisplayOnce(dpy, 10);
        }
        xdg_toplevel_destroy(tl2);
        xdg_surface_destroy(xs2);
        wl_surface_destroy(s2);
        xdg_toplevel_destroy(tl1);
        xdg_surface_destroy(xs1);
        wl_surface_destroy(s1);
        wl_display_disconnect(dpy);
    });

    ScopedThreadStop guardT1{stop, t1};
    QTRY_COMPARE(mountedSpy.count(), 1);
    QTRY_COMPARE(extraSpy.count(), 1);
    QCOMPARE(comp.rejectedToplevelCount(), 1);
    QTRY_VERIFY(st.closeCount.load() >= 1);
    stop.store(true);
    t1.join();

    // 2. Unknown raw wl_client (not registered via attachClient) creates a toplevel -> rejected!
    int sv[2] = {-1, -1};
    QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
    wl_client* rogue = wl_client_create(comp.wlDisplay(), sv[0]);
    QVERIFY(rogue != nullptr);

    RawClientState rogueSt;
    std::atomic<bool> rogueDone{false};
    std::thread t2([&]() {
        wl_display* dpy = wl_display_connect_to_fd(sv[1]);
        wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kRegListener, &rogueSt);
        wl_display_roundtrip(dpy);
        wl_surface* s = wl_compositor_create_surface(rogueSt.compositor);
        xdg_surface* xs = xdg_wm_base_get_xdg_surface(rogueSt.wmBase, s);
        xdg_toplevel* tl = xdg_surface_get_toplevel(xs);
        xdg_toplevel_add_listener(tl, &kToplevelListener, &rogueSt);
        wl_surface_commit(s);
        wl_display_roundtrip(dpy);
        xdg_toplevel_destroy(tl);
        xdg_surface_destroy(xs);
        wl_surface_destroy(s);
        wl_display_disconnect(dpy);
        rogueDone.store(true);
    });

    while (!rogueDone.load()) pumpEventsMs(10);
    t2.join();
    QCOMPARE(unknownSpy.count(), 1);
    QCOMPARE(comp.rejectedUnknownClientToplevelCount(), 1);
    QVERIFY(rogueSt.closeCount.load() >= 1);
}

void TestFormACompositor::viewEndedAsItsSecondWindowIsRefused()
{
    FormACompositor comp;
    QVERIFY(comp.start());
    const QString mod = QStringLiteral("a view module with a long name");
    const QString inst = QStringLiteral("and an instance with a long name");
    QStringList heard;
    connect(&comp, &FormACompositor::extraToplevelRejected, &comp, [&] { comp.detachClient(mod, inst); });
    connect(&comp, &FormACompositor::extraToplevelRejected, &comp,
        [&](const QString& m, const QString& i) { heard << m << i; });

    RawView view(comp.attachClient(mod, inst));
    QVERIFY(view.open());
    view.askForWindow();
    QVERIFY(view.until([&] { return !heard.isEmpty(); }));
    QCOMPARE(heard, QStringList({mod, inst}));
}

void TestFormACompositor::everyFrameIsAnsweredOnce()
{
    FormACompositor comp;
    QVERIFY(comp.start());
    QSignalSpy frames(&comp, &FormACompositor::viewFrameUpdated);
    RawView view(comp.attachClient(QStringLiteral("mod_a"), QStringLiteral("inst_1")));
    QVERIFY(view.open());

    // Two at once, and then as a view does it: the next one when the last is answered.
    view.showFrame();
    view.showFrame();
    QVERIFY(view.until([&] { return view.framesDone >= 2; }));
    QCOMPARE(frames.count(), 2);
    for (int shown = 3; shown <= 20; ++shown) {
        view.showFrame();
        QVERIFY(view.until([&] { return view.framesDone >= shown; }));
        QCOMPARE(view.framesDone, shown);
        QCOMPARE(frames.count(), shown);
    }
}

void TestFormACompositor::hostileWlShmFtruncateDoesNotSigbus()
{
    FormACompositor comp;
    QVERIFY(comp.start());

    // 1. Hostile client sends UNSEALED memfd, creates wl_shm_pool + wl_buffer, then calls
    //    `ftruncate(fd, 0)` BEFORE committing! Compositor MUST NOT crash with SIGBUS [Q3-C1, NC7]!
    ScopedFd hostileFd = comp.attachClient(QStringLiteral("hostile"), QStringLiteral("inst_h"));
    QVERIFY(hostileFd.valid());
    int hRaw = hostileFd.release();
    std::atomic<bool> hostileDone{false};
    std::thread hostileThread([&]() {
        wl_display* dpy = wl_display_connect_to_fd(hRaw);
        RawClientState st;
        wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kRegListener, &st);
        wl_display_roundtrip(dpy);

        wl_surface* surf = wl_compositor_create_surface(st.compositor);
        xdg_surface* xs = xdg_wm_base_get_xdg_surface(st.wmBase, surf);
        xdg_surface_add_listener(xs, &kXdgSurfListener, &st);
        xdg_toplevel* tl = xdg_surface_get_toplevel(xs);
        wl_surface_commit(surf);
        wl_display_roundtrip(dpy);

        constexpr int w = 64;
        constexpr int h = 64;
        constexpr int stride = w * 4;
        constexpr int bytes = stride * h;
        int mfd = ::memfd_create("hostile-shm", MFD_CLOEXEC);  // Deliberately UNSEALED!
        if (mfd >= 0 && ::ftruncate(mfd, bytes) == 0) {
            wl_shm_pool* pool = wl_shm_create_pool(st.shm, mfd, bytes);
            wl_buffer* buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
            wl_display_flush(dpy);
            // Attack: shrink backing file to 0 bytes before compositor reads pixels!
            const int trc = ::ftruncate(mfd, 0);
            (void)trc;
            wl_surface_attach(surf, buf, 0, 0);
            wl_surface_damage(surf, 0, 0, w, h);
            wl_surface_commit(surf);
            wl_display_roundtrip(dpy);
            wl_buffer_destroy(buf);
            wl_shm_pool_destroy(pool);
        }
        if (mfd >= 0) ::close(mfd);
        xdg_toplevel_destroy(tl);
        xdg_surface_destroy(xs);
        wl_surface_destroy(surf);
        wl_display_disconnect(dpy);
        hostileDone.store(true);
    });

    while (!hostileDone.load()) pumpEventsMs(10);
    hostileThread.join();
    QVERIFY(comp.shmAccessCount() >= 1);

    // 2. Benign client connects AFTER hostile attack and commits a solid 0xFF112233 frame:
    //    proves compositor survived completely intact!
    QSignalSpy frameSpy(&comp, &FormACompositor::viewFrameUpdated);
    ScopedFd benignFd = comp.attachClient(QStringLiteral("benign"), QStringLiteral("inst_b"));
    QVERIFY(benignFd.valid());
    int bRaw = benignFd.release();
    std::atomic<bool> stopBenign{false};
    std::thread benignThread([&]() {
        wl_display* dpy = wl_display_connect_to_fd(bRaw);
        RawClientState st;
        wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kRegListener, &st);
        wl_display_roundtrip(dpy);

        wl_surface* surf = wl_compositor_create_surface(st.compositor);
        xdg_surface* xs = xdg_wm_base_get_xdg_surface(st.wmBase, surf);
        xdg_surface_add_listener(xs, &kXdgSurfListener, &st);
        xdg_toplevel* tl = xdg_surface_get_toplevel(xs);
        wl_surface_commit(surf);
        wl_display_roundtrip(dpy);

        constexpr int w = 32;
        constexpr int h = 32;
        constexpr int stride = w * 4;
        constexpr int bytes = stride * h;
        int mfd = ::memfd_create("benign-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (mfd >= 0 && ::ftruncate(mfd, bytes) == 0) {
            void* mem = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
            if (mem != MAP_FAILED) {
                auto* px = static_cast<std::uint32_t*>(mem);
                for (int i = 0; i < w * h; ++i) px[i] = 0xFF112233u;
                ::munmap(mem, bytes);
            }
            ::fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
            wl_shm_pool* pool = wl_shm_create_pool(st.shm, mfd, bytes);
            wl_buffer* buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
            wl_surface_attach(surf, buf, 0, 0);
            wl_surface_damage(surf, 0, 0, w, h);
            wl_surface_commit(surf);
            wl_display_roundtrip(dpy);
            while (!stopBenign.load()) {
                pumpClientDisplayOnce(dpy, 10);
            }
            wl_buffer_destroy(buf);
            wl_shm_pool_destroy(pool);
        }
        if (mfd >= 0) ::close(mfd);
        xdg_toplevel_destroy(tl);
        xdg_surface_destroy(xs);
        wl_surface_destroy(surf);
        wl_display_disconnect(dpy);
    });

    ScopedThreadStop guardBenign{stopBenign, benignThread};
    QTRY_VERIFY(!comp.lastFrame(QStringLiteral("benign"), QStringLiteral("inst_b")).isNull());
    const QImage frame = comp.lastFrame(QStringLiteral("benign"), QStringLiteral("inst_b"));
    QCOMPARE(frame.size(), QSize(32, 32));
    QCOMPARE(frame.pixel(5, 5), qRgb(0x11, 0x22, 0x33));
    stopBenign.store(true);
    benignThread.join();
}

void TestFormACompositor::trustedDialogFocusRevocation()
{
    MockHostTable mockHost;
    FormACompositor comp(&mockHost.table);
    QVERIFY(comp.start());

    QSignalSpy mountedSpy(&comp, &FormACompositor::viewSurfaceMounted);
    ScopedFd clientFd = comp.attachClient(QStringLiteral("mod_k"), QStringLiteral("inst_k"));
    QVERIFY(clientFd.valid());

    RawClientState st;
    std::atomic<bool> stop{false};
    int fdRaw = clientFd.release();
    std::thread clientThread([&]() {
        wl_display* dpy = wl_display_connect_to_fd(fdRaw);
        wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kRegListener, &st);
        wl_display_roundtrip(dpy);
        wl_surface* surf = wl_compositor_create_surface(st.compositor);
        xdg_surface* xs = xdg_wm_base_get_xdg_surface(st.wmBase, surf);
        xdg_surface_add_listener(xs, &kXdgSurfListener, &st);
        xdg_toplevel* tl = xdg_surface_get_toplevel(xs);
        wl_surface_commit(surf);
        wl_display_roundtrip(dpy);

        while (!stop.load()) {
            pumpClientDisplayOnce(dpy, 10);
        }
        xdg_toplevel_destroy(tl);
        xdg_surface_destroy(xs);
        wl_surface_destroy(surf);
        if (st.keyboard) lcn_view_keyboard_v1_destroy(st.keyboard);
        wl_display_disconnect(dpy);
    });

    ScopedThreadStop guardClient{stop, clientThread};
    QTRY_COMPARE(mountedSpy.count(), 1);
    QWidget* w = comp.surfaceWidget(QStringLiteral("mod_k"), QStringLiteral("inst_k"));
    QVERIFY(w != nullptr);
    QVERIFY(!w->acceptDrops());
    QCOMPARE(mockHost.refuseDropsCalls, 1);

    // Send a key BEFORE trusted dialog opens -> reaches client!
    {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QApplication::sendEvent(w, &press);
        QApplication::sendEvent(w, &release);
    }
    QTRY_VERIFY(st.keyPressCount.load() >= 1);
    QVERIFY(st.hasKeyboard.load());
    const int beforeDialog = st.keyPressCount.load();

    // Open trusted dialog via single-image host table observer [Q3-C4, NC4]:
    // keyboard focus MUST be revoked immediately and keys MUST NOT reach the view!
    mockHost.notifyTrustedDialog(true);
    QVERIFY(comp.isTrustedDialogOpen());
    QTRY_VERIFY(!st.hasKeyboard.load());

    {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_B, Qt::NoModifier, QStringLiteral("b"));
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_B, Qt::NoModifier, QStringLiteral("b"));
        QApplication::sendEvent(w, &press);
        QApplication::sendEvent(w, &release);
    }
    pumpEventsMs(80);
    QVERIFY(!st.hasKeyboard.load());
    QCOMPARE(st.keyPressCount.load(), beforeDialog);

    // Close trusted dialog -> keys flow again!
    mockHost.notifyTrustedDialog(false);
    QVERIFY(!comp.isTrustedDialogOpen());
    {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_C, Qt::NoModifier, QStringLiteral("c"));
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_C, Qt::NoModifier, QStringLiteral("c"));
        QApplication::sendEvent(w, &press);
        QApplication::sendEvent(w, &release);
    }
    QTRY_VERIFY(st.keyPressCount.load() > beforeDialog);

    stop.store(true);
    clientThread.join();
}

void TestFormACompositor::aViewHearsTheKeysOfItsOwnFocusOnly()
{
    MockHostTable mockHost;
    QWidget frame;
    FormACompositor comp(&mockHost.table);
    QVERIFY(comp.start());
    RawView a(comp.attachClient(QStringLiteral("mod_a"), QStringLiteral("inst_a")));
    RawView b(comp.attachClient(QStringLiteral("mod_b"), QStringLiteral("inst_b")));
    QVERIFY(a.open());
    QVERIFY(b.open());
    // A host asks for Wayland's own keyboard all the same. It would say the person's layout.
    wl_keyboard_add_listener(wl_seat_get_keyboard(a.st.seat), &kSeatKeyboardListener, &a.st);
    QLineEdit field(&frame);
    QPointer<QWidget> viewA = comp.surfaceWidget(QStringLiteral("mod_a"), QStringLiteral("inst_a"));
    QPointer<QWidget> viewB = comp.surfaceWidget(QStringLiteral("mod_b"), QStringLiteral("inst_b"));
    for (QWidget* view : {viewA.data(), viewB.data()}) view->setParent(&frame);
    frame.show();
    QVERIFY(QTest::qWaitForWindowActive(&frame));

    // To the widget that has the focus, as an application does it.
    const auto key = [](QEvent::Type type, Qt::Key k, quint32 sign = 0, bool again = false) {
        QKeyEvent event(type, k, Qt::NoModifier, k, sign != 0 ? sign : k + 0x20u, 0,
            sign != 0 ? QString() : QString(QChar(static_cast<char16_t>(k)).toLower()), again);
        QApplication::sendEvent(QApplication::focusWidget(), &event);
    };
    const auto moveOver = [](QWidget* view, Qt::KeyboardModifiers held) {
        QMouseEvent move(QEvent::MouseMove, QPointF(5, 5), QPointF(5, 5), Qt::NoButton, Qt::NoButton, held);
        QApplication::sendEvent(view, &move);
    };

    // The last key of what is typed into the embedder's field comes up in the view, and repeats there.
    field.setFocus();
    key(QEvent::KeyPress, Qt::Key_X);
    viewA->setFocus();
    key(QEvent::KeyPress, Qt::Key_X, 0, true);
    key(QEvent::KeyRelease, Qt::Key_X);
    // A key goes down in one view and comes up in the other, and an accent waits for its letter then.
    key(QEvent::KeyPress, Qt::Key_A);
    key(QEvent::KeyPress, Qt::Key_Dead_Acute, 0xfe51);
    viewB->setFocus();
    key(QEvent::KeyPress, Qt::Key_A, 0, true);
    key(QEvent::KeyRelease, Qt::Key_A);
    key(QEvent::KeyPress, Qt::Key_O);
    key(QEvent::KeyRelease, Qt::Key_O);
    // The pointer says what is held to the view that has the keyboard only: the other one could count the capitals.
    for (QWidget* view : {viewA.data(), viewB.data()}) {
        moveOver(view, Qt::ShiftModifier);
        moveOver(view, Qt::NoModifier);
    }
    // An accent, and a trusted dialog before its letter.
    key(QEvent::KeyPress, Qt::Key_Dead_Acute, 0xfe51);
    mockHost.notifyTrustedDialog(true);
    key(QEvent::KeyPress, Qt::Key_P);
    for (QWidget* view : {viewA.data(), viewB.data()}) moveOver(view, Qt::ShiftModifier);
    key(QEvent::KeyRelease, Qt::Key_P);
    mockHost.notifyTrustedDialog(false);
    key(QEvent::KeyPress, Qt::Key_E);
    key(QEvent::KeyRelease, Qt::Key_E);

    const QStringList inA{QStringLiteral("enter"), QStringLiteral("down A a"), QStringLiteral("up A "),
        QStringLiteral("leave")};
    const QStringList inB{QStringLiteral("enter"), QStringLiteral("down O o"), QStringLiteral("up O o"),
        QStringLiteral("held 33554432"), QStringLiteral("held 0"), QStringLiteral("leave"), QStringLiteral("enter"), QStringLiteral("down E e"), QStringLiteral("up E e")};
    (void)b.until([&] { return b.st.heard.size() >= inB.size(); });
    (void)a.until([&] { return a.st.heard.size() >= inA.size(); });
    QCOMPARE(a.st.heard, inA);
    QCOMPARE(b.st.heard, inB);
}

// Qt's compositor would take every key of the whole program and work it out again by a layout of its own, which is `us`.
// The numbers are those of the ö key on a German keyboard, as X and Wayland send them.
void TestFormACompositor::theProgramsOwnKeysStayAsTyped()
{
    FormACompositor comp;
    QVERIFY(comp.start());
    QLineEdit field;
    field.show();
    QVERIFY(QTest::qWaitForWindowActive(&field));
    for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        QWindowSystemInterface::handleExtendedKeyEvent(
            field.windowHandle(), type, Qt::Key_Odiaeresis, Qt::NoModifier, 47, 0xf6, 0, QStringLiteral("ö"));
    }
    QTRY_VERIFY(!field.text().isEmpty());
    QCOMPARE(field.text(), QStringLiteral("ö"));
}

void TestFormACompositor::somethingElseThatChangesTheKeysIsRefused()
{
    QWindowSystemEventHandler*& inPlace = QWindowSystemInterfacePrivate::eventHandler;
    const auto putBack = qScopeGuard([&inPlace, was = inPlace] { inPlace = was; });
    QWindowSystemEventHandler another;  // As a `QWaylandCompositor` installs one that is made first.
    inPlace = &another;

    FormACompositor comp;
    QString why;
    QVERIFY(!comp.start(&why));
    QVERIFY(!comp.isRunning());
    QVERIFY2(why.contains(QLatin1String("QWaylandCompositor")), qPrintable(why));
}

QTEST_MAIN(TestFormACompositor)
#include "tst_form_a_compositor.moc"
