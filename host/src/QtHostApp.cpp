#include "QtHostApp.hpp"

#include "QmlAdapter.hpp"
#if defined(__linux__) && !LCN_QT_HOST_WITH_WIDGETS
#include "FormAViewHost.hpp"
#endif

#include <lcn/member.h>
#include <lcn/stubcheck.h>
#include <lcn/trusted_qt_host.h>
#include <lcn/qt/Embedder.h>
#include <lcn/qt/QmlOpenUrlRefusal.h>
#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/ViewDrops.h>
#include <lcn/qt/ViewEnvironment.h>
#include <lcn/qt/ViewKitQml.h>
#include <lcn/qt/ViewLog.h>
#include <lcn/qt/ViewShortcuts.h>
#include <lcn/qt/ViewWindows.h>

#if LCN_QT_HOST_WITH_WIDGETS
#include <lcn/qt/TrustedDialog.h>
#include <QApplication>
#include <QDialog>
#else
#include <QGuiApplication>
#endif

#include <QCoreApplication>
#include <QEventLoop>
#include <QMetaObject>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>
#include <QThread>
#include <QTimer>
#include <QWindow>

#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace {

#if LCN_MEMBER_API_VERSION < 2
#error "logos-qt-host Q2 requires LCN_MEMBER_API_VERSION >= 2 (logos-core-nim C2)"
#endif

struct HostState {
    lcn_tn_list* trustedList = nullptr;
    void* adapterHandle = nullptr;
    std::atomic<bool> appAlive{false};

    std::mutex channelMu;
    lcn_host_channel_fn channelFn = nullptr;
    void* channelUser = nullptr;

#if LCN_QT_HOST_WITH_WIDGETS
    lcn_trusted_dialog_observer_fn dialogObserverFn = nullptr;
    void* dialogObserverUser = nullptr;
    int openTrustedDialogs = 0;
#endif
};

#if LCN_QT_HOST_WITH_WIDGETS
class TrustedDialogTracker final : public QObject {
public:
    TrustedDialogTracker(HostState* host, QDialog* dlg) : QObject(dlg), host_(host), dlg_(dlg)
    {
        if (dlg_ != nullptr) {
            dlg_->installEventFilter(this);
            if (dlg_->isVisible()) markOpen(true);
        }
    }
    ~TrustedDialogTracker() override { markOpen(false); }

protected:
    bool eventFilter(QObject* watched, QEvent* ev) override
    {
        if (watched == dlg_) {
            if (ev->type() == QEvent::Show) {
                markOpen(true);
            } else if (ev->type() == QEvent::Hide || ev->type() == QEvent::Close) {
                markOpen(false);
            }
        }
        return QObject::eventFilter(watched, ev);
    }

private:
    void markOpen(bool open)
    {
        if (open == isOpen_ || host_ == nullptr) return;
        isOpen_ = open;
        const bool wasAny = host_->openTrustedDialogs > 0;
        host_->openTrustedDialogs += open ? 1 : -1;
        if (host_->openTrustedDialogs < 0) host_->openTrustedDialogs = 0;
        const bool nowAny = host_->openTrustedDialogs > 0;
        if (wasAny != nowAny && host_->dialogObserverFn != nullptr) {
            host_->dialogObserverFn(host_->dialogObserverUser, nowAny ? 1 : 0);
        }
    }

    HostState* host_ = nullptr;
    QDialog* dlg_ = nullptr;
    bool isOpen_ = false;
};
#endif

HostState* g_activeHost = nullptr;
lcn_trusted_qt_host_v1_t g_trustedTable{};

std::string executableRealPath()
{
    char rawBuf[PATH_MAX];
#if defined(__APPLE__)
    uint32_t sz = sizeof(rawBuf);
    if (_NSGetExecutablePath(rawBuf, &sz) != 0) {
        return {};
    }
#else
    const ssize_t n = ::readlink("/proc/self/exe", rawBuf, sizeof(rawBuf) - 1);
    if (n <= 0) return {};
    rawBuf[n] = '\0';
#endif
    char realBuf[PATH_MAX];
    if (::realpath(rawBuf, realBuf) == nullptr) {
        return {};
    }
    return std::string(realBuf);
}

std::string parentDir(const std::string& path)
{
    const std::size_t slash = path.rfind('/');
    if (slash == std::string::npos || slash == 0u) return "/";
    return path.substr(0, slash);
}

bool dirExists(const std::string& p)
{
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool pathIsUnder(const std::string& p, const char* root)
{
    const std::size_t rlen = std::strlen(root);
    if (p.size() < rlen) return false;
    if (p.compare(0, rlen, root) != 0) return false;
    return p.size() == rlen || p[rlen] == '/';
}

// Builds minimal, canonicalized, deduplicated `extra.read_only` entries for `--sandbox` [Q2-C4].
// NEVER includes `"/nix/store"` (which would collide with C2's resource_dir overlap check); skips
// OS roots already granted by sandbox_linux.c / sandbox_darwin.c.
std::vector<std::string> buildSandboxExtraReadOnly(const std::string& adapterDir)
{
    std::vector<std::string> raw;
    auto pushColonList = [&](const char* val) {
        if (val == nullptr || val[0] == '\0') return;
        std::string_view sv(val);
        std::size_t pos = 0;
        while (pos <= sv.size()) {
            const std::size_t colon = sv.find(':', pos);
            const std::string_view part
                = colon == std::string_view::npos ? sv.substr(pos) : sv.substr(pos, colon - pos);
            if (!part.empty()) raw.emplace_back(part);
            if (colon == std::string_view::npos) break;
            pos = colon + 1u;
        }
    };

    if (!adapterDir.empty()) raw.push_back(adapterDir);
#ifdef LCN_QT_QML_DIR
    pushColonList(LCN_QT_QML_DIR);
#endif
#ifdef LCN_QT_PLUGINS_DIR
    pushColonList(LCN_QT_PLUGINS_DIR);
#endif
    pushColonList(std::getenv("QML2_IMPORT_PATH"));
    pushColonList(std::getenv("QML_IMPORT_PATH"));
    pushColonList(std::getenv("QT_PLUGIN_PATH"));
#if defined(__APPLE__)
    raw.emplace_back("/Library/Fonts");
#endif

    std::vector<std::string> out;
    constexpr std::size_t kMaxExtraRo = 16u;
    for (const std::string& cand : raw) {
        if (out.size() >= kMaxExtraRo) break;
        char realBuf[PATH_MAX];
        if (::realpath(cand.c_str(), realBuf) == nullptr) continue;
        const std::string canon(realBuf);
        if (canon.empty() || canon == "/" || canon == "/nix/store") continue;
        if (!dirExists(canon)) continue;
#if defined(__APPLE__)
        if (pathIsUnder(canon, "/System") || pathIsUnder(canon, "/usr/lib")) continue;
#else
        if (pathIsUnder(canon, "/usr/lib") || pathIsUnder(canon, "/usr/lib64") || pathIsUnder(canon, "/lib")
            || pathIsUnder(canon, "/lib64")) {
            continue;
        }
#endif
        bool dup = false;
        for (const std::string& existing : out) {
            if (existing == canon) {
                dup = true;
                break;
            }
        }
        if (!dup) out.push_back(canon);
    }
    return out;
}

// Before-load hook: delegates to liblcn_stubcheck (TRUSTED-NATIVE.md §3, G1152).
int beforeLoadHook(void* hostData, const char* module, const char* hashSuite, const uint8_t* digest, size_t digestLen,
    const char* /*path*/, char* reason, size_t reasonCap)
{
    auto* st = static_cast<HostState*>(hostData);
    lcn_sc_kind kind = LCN_SC_STUB;
    return lcn_sc_check(st ? st->trustedList : nullptr, module, hashSuite, digest, digestLen, &kind, reason, reasonCap);
}

// Compile-time signature check against liblcn_member's hook typedef (TRUSTED-NATIVE.md §3).
[[maybe_unused]] const lcn_member_before_load_fn kBeforeLoadSigCheck = &beforeLoadHook;

void runOnMainHook(void* hostData, void (*fn)(void*), void* arg)
{
    if (fn == nullptr) return;
    QCoreApplication* app = QCoreApplication::instance();
    if (app == nullptr) {
        fn(arg);
        return;
    }
    if (QThread::currentThread() == app->thread()) {
        fn(arg);
        return;
    }
    // [Q2-R2] Refuse cross-thread BlockingQueuedConnection once GUI drain has completed so
    // `liblcn_member`'s `onMain` check (`if not c.ran: carrierLost(...)`) terminates cleanly
    // instead of blocking forever on a stopped Qt event queue.
    const auto* st = static_cast<const HostState*>(hostData);
    if (st != nullptr && !st->appAlive.load(std::memory_order_acquire)) {
        return;
    }
    QMetaObject::invokeMethod(app, [fn, arg]() { fn(arg); }, Qt::BlockingQueuedConnection);
}

[[maybe_unused]] const lcn_member_run_on_main_fn kRunOnMainSigCheck = &runOnMainHook;

void onChannelHook(void* hostData, const char* channel, const char* peerModule, const char* peerInstance, int fd)
{
    auto* st = static_cast<HostState*>(hostData);
    lcn_host_channel_fn fn = nullptr;
    void* user = nullptr;
    if (st != nullptr) {
        std::lock_guard<std::mutex> lock(st->channelMu);
        fn = st->channelFn;
        user = st->channelUser;
    }
    if (fn != nullptr) {
        fn(user, channel, peerModule, peerInstance, fd);
        return;
    }
    if (fd >= 0) {
        ::close(fd);
    }
}

[[maybe_unused]] const lcn_member_channel_fn kOnChannelSigCheck = &onChannelHook;

int tableRegisterChannelHandler(void* hostCtx, lcn_host_channel_fn fn, void* user)
{
    auto* st = static_cast<HostState*>(hostCtx);
    if (st == nullptr) return -1;
    std::lock_guard<std::mutex> lock(st->channelMu);
    if (fn != nullptr && st->channelFn != nullptr) return -1;
    st->channelFn = fn;
    st->channelUser = fn != nullptr ? user : nullptr;
    return 0;
}

#if LCN_QT_HOST_WITH_WIDGETS
int tableRegisterTrustedDialogObserver(void* hostCtx, lcn_trusted_dialog_observer_fn fn, void* user)
{
    auto* st = static_cast<HostState*>(hostCtx);
    if (st == nullptr) return -1;
    if (fn != nullptr && st->dialogObserverFn != nullptr) return -1;
    st->dialogObserverFn = fn;
    st->dialogObserverUser = fn != nullptr ? user : nullptr;
    if (fn != nullptr && st->openTrustedDialogs > 0) {
        fn(user, 1);
    }
    return 0;
}
#endif

int tableRegisterEngineSetup(void* /*hostCtx*/, lcn_engine_setup_fn fn, void* user)
{
    return lcn::qt_host::registerAdapterEngineSetup(fn, user);
}

int tableRegisterSurfaceHooks(void* /*hostCtx*/, lcn_view_mount_fn onMount, lcn_view_withdraw_fn onWithdraw, void* user)
{
    return lcn::qt_host::registerAdapterSurfaceHooks(onMount, onWithdraw, user);
}

void tableAllowViewWindow(void* /*hostCtx*/, void* qwindow)
{
    lcn::qt::sandbox::allowWindow(static_cast<QWindow*>(qwindow));
}

void tableRefuseViewDrops(void* /*hostCtx*/, void* qobject)
{
    lcn::qt::sandbox::refuseDrops(static_cast<QObject*>(qobject));
}

#if LCN_QT_HOST_WITH_WIDGETS
void* tableTrustDialog(void* hostCtx, void* qdialog)
{
    auto* dlg = static_cast<QDialog*>(qdialog);
    QObject* helper = lcn::qt::trustDialog(dlg);
    auto* st = static_cast<HostState*>(hostCtx);
    if (st != nullptr && dlg != nullptr && helper != nullptr) {
        new TrustedDialogTracker(st, dlg);
    }
    return helper;
}
#endif

bool startsWith(std::string_view s, std::string_view prefix)
{
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const lcn_trusted_qt_host_v1_t* lcn_trusted_qt_host_v1(void)
{
    if (g_activeHost == nullptr) return nullptr;
    return &g_trustedTable;
}

namespace lcn::qt_host {

void drainGuiEventsUntilDone(const std::atomic<bool>& done)
{
    while (!done.load(std::memory_order_acquire)) {
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
    }
}

int runHostMain(int argc, char** argv)
{
  // 1. Parse host CLI args strictly before constructing Qt or calling lcn_host_start [Q2-C3].
  //    Never forward `-platformpluginpath` or `-plugin` to Qt! Only forward `argv[0]` plus any
  //    `-qmljsdebugger=...` (so Qt's QT_NO_QML_DEBUGGER refusal is directly observable).
    std::string embedderName =
#if LCN_QT_HOST_WITH_WIDGETS
        "lcn-qt-host";
#else
        "lcn-qt-view-host";
#endif
    std::vector<char*> memberArgv;
    std::vector<char*> qtArgv;
    if (argc > 0 && argv != nullptr && argv[0] != nullptr) {
        memberArgv.push_back(argv[0]);
        qtArgv.push_back(argv[0]);
    } else {
        static char kFallbackProg[] = "lcn-qt-host";
        memberArgv.push_back(kFallbackProg);
        qtArgv.push_back(kFallbackProg);
    }

    for (int i = 1; i < argc && argv != nullptr; ++i) {
        if (argv[i] == nullptr) continue;
        const std::string_view arg(argv[i]);
        if (startsWith(arg, "--embedder-name=")) {
            const std::string_view val = arg.substr(std::strlen("--embedder-name="));
            if (!val.empty() && val.size() <= 128u) {
                embedderName = std::string(val);
            }
            continue;
        }
        if (startsWith(arg, "-qmljsdebugger=")) {
            qtArgv.push_back(argv[i]);
            continue;
        }
        if (arg == "--sandbox" || arg == "--allow-core-dumps" || startsWith(arg, "--parent=")) {
            memberArgv.push_back(argv[i]);
            continue;
        }
        std::fprintf(stderr, "%s: unknown argument: %s\n", memberArgv[0], argv[i]);
        return 2;
    }
    const int memberArgc = static_cast<int>(memberArgv.size());
    memberArgv.push_back(nullptr);

  // `qtArgc` and `qtArgv` stay alive in runHostMain's stack frame for the full life of `app`
  // because QCoreApplication stores `int& argc` by reference [Q2-C3].
    int qtArgc = static_cast<int>(qtArgv.size());
    qtArgv.push_back(nullptr);

  // 2. Process duties from liblcn_member (core dumps, SIGPIPE, parent watch, fds 3..6).
  //    Never returns on failure (exits 2 or 70).
    lcn_member_fds_t fds{};
    fds.size = sizeof(fds);
    lcn_host_start(memberArgc, memberArgv.data(), &fds);

  // 3. Load trusted-native.list beside our executable BEFORE sandbox lockdown [G1153].
    HostState hostState{};
    char errBuf[512];
    errBuf[0] = '\0';
    if (lcn_tn_load_beside_program(&hostState.trustedList, errBuf, sizeof(errBuf)) != 0) {
        std::fprintf(stderr, "%s: trusted-native list error: %s\n", memberArgv[0], errBuf);
        return 70;
    }

  // 4. Resolve our executable folder and load our private zero-Qt `liblcn_qml_adapter` shim by
  //    full path (`<exeDir>/../libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`), then bind
  //    this single host image's C++ QML adapter into it BEFORE sandbox & member start [Q2-C1].
    const std::string selfPath = executableRealPath();
    if (selfPath.empty()) {
        std::fprintf(stderr, "%s: cannot determine executable path\n", memberArgv[0]);
        lcn_tn_free(hostState.trustedList);
        return 70;
    }
    const std::string exeDir = parentDir(selfPath);
    const std::string prefixDir = parentDir(exeDir);
    const std::string appLibDir = prefixDir + "/lib";
    const std::string adapterDir = prefixDir + "/libexec/lcn-qt-host";
#if defined(__APPLE__)
    const std::string adapterPath = adapterDir + "/liblcn_qml_adapter.dylib";
#else
    const std::string adapterPath = adapterDir + "/liblcn_qml_adapter.so";
#endif

    hostState.adapterHandle = ::dlopen(adapterPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (hostState.adapterHandle == nullptr) {
        std::fprintf(stderr, "%s: failed to load %s: %s\n", memberArgv[0], adapterPath.c_str(), ::dlerror());
        lcn_tn_free(hostState.trustedList);
        return 70;
    }

    using BindFn = int (*)(const lcn_qml_adapter_host_vtable_t*);
    using UnbindFn = void (*)();
    BindFn bindFn = nullptr;
    UnbindFn unbindFn = nullptr;
    {
        void* symBind = ::dlsym(hostState.adapterHandle, "lcn_qml_adapter_bind_host");
        void* symUnbind = ::dlsym(hostState.adapterHandle, "lcn_qml_adapter_unbind_host");
        if (symBind == nullptr || symUnbind == nullptr) {
            std::fprintf(stderr, "%s: adapter shim missing bind symbols\n", memberArgv[0]);
            lcn_tn_free(hostState.trustedList);
            return 70;
        }
        bindFn = reinterpret_cast<BindFn>(symBind);
        unbindFn = reinterpret_cast<UnbindFn>(symUnbind);
    }

    AdapterHostConfig adapterCfg{};
    adapterCfg.appLibDir = appLibDir;
    const lcn_qml_adapter_host_vtable_t* vtable = initQmlAdapterHost(adapterCfg);
    if (bindFn(vtable) != 0) {
        std::fprintf(stderr, "%s: failed to bind QML adapter host vtable\n", memberArgv[0]);
        lcn_tn_free(hostState.trustedList);
        return 70;
    }

  // 5. Create member handle and (if --sandbox) apply OS confinement WHILE SINGLE-THREADED before
  //    constructing Qt [Q2-C4, HOST-PROGRAM.md §9].
    lcn_member_hooks_t hooks{};
    hooks.size = sizeof(hooks);
    hooks.flags = LCN_MEMBER_RETURN;
    hooks.host_data = &hostState;
    hooks.before_load = &beforeLoadHook;
    hooks.run_on_main = &runOnMainHook;
    hooks.on_channel = &onChannelHook;

    lcn_member_t* member = lcn_member_new(&fds, &hooks, errBuf, sizeof(errBuf));
    if (member == nullptr) {
        std::fprintf(stderr, "%s: lcn_member_new failed: %s\n", memberArgv[0], errBuf);
        unbindFn();
        lcn_tn_free(hostState.trustedList);
        return 70;
    }

    if (fds.sandbox != 0) {
        const std::vector<std::string> roStrings = buildSandboxExtraReadOnly(adapterDir);
        std::vector<const char*> roPtrs;
        roPtrs.reserve(roStrings.size());
        for (const std::string& s : roStrings) roPtrs.push_back(s.c_str());

        lcn_sandbox_extra_t extra{};
        extra.size = sizeof(extra);
        extra.read_only = roPtrs.empty() ? nullptr : roPtrs.data();
        extra.read_only_len = roPtrs.size();
        extra.keep_fds = nullptr;
        extra.keep_fds_len = 0;

        if (lcn_member_sandbox(member, &extra, errBuf, sizeof(errBuf)) != 0) {
            std::fprintf(stderr, "%s: lcn_member_sandbox failed: %s\n", memberArgv[0], errBuf);
            lcn_member_free(member);
            unbindFn();
            lcn_tn_free(hostState.trustedList);
            return 70;
        }
    }

  // 6. Initialize LcnQt::guard process settings in the exact order mandated by guard/README.md
  //    and PRESENTATION-PROFILE.md §3.
    {
        lcn::qt::EmbedderNames names;
        names.displayName = QString::fromStdString(embedderName);
        lcn::qt::setEmbedderNames(std::move(names));
    }
    lcn::qt::clearViewWideningVariables();
    lcn::qt::sandbox::refuseNativeMenus();
    qputenv("QML_DISABLE_DISK_CACHE", "1");
    qunsetenv("QML_IMPORT_PATH");
    qunsetenv("QML_PLUGIN_PATH");
#ifdef LCN_QT_QML_DIR
    if (LCN_QT_QML_DIR[0] != '\0') {
        qputenv("QML2_IMPORT_PATH", LCN_QT_QML_DIR);
    }
#endif
#ifdef LCN_QT_PLUGINS_DIR
    if (LCN_QT_PLUGINS_DIR[0] != '\0') {
        qputenv("QT_PLUGIN_PATH", LCN_QT_PLUGINS_DIR);
    }
#endif
#if defined(__linux__)
    qputenv("QT_QUICK_BACKEND", "software");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
#if !LCN_QT_HOST_WITH_WIDGETS
    // [G1185, Q3] Form A Linux view host renders strictly via QQuickRenderControl + direct
    // libwayland-client over C2's `surface` channel — NEVER ambient DISPLAY / WAYLAND_DISPLAY!
    qunsetenv("DISPLAY");
    qunsetenv("WAYLAND_DISPLAY");
    qunsetenv("WAYLAND_SOCKET");
    qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
#endif

#if LCN_QT_HOST_WITH_WIDGETS
    QApplication app(qtArgc, qtArgv.data());
#else
    QGuiApplication app(qtArgc, qtArgv.data());
#endif
    app.setQuitOnLastWindowClosed(false);

    QQuickStyle::setStyle(QStringLiteral("Basic"));
    lcn::qt::view_kit::initResources();
    lcn::qt::sandbox::installViewLog();
    lcn::qt::installQmlOpenUrlRefusal();
    lcn::qt::sandbox::installCombinedShortcutMatcher();
    lcn::qt::sandbox::refuseViewWindows();

  // Populate single-image trusted host table [Q2-C1, §4 Q3].
    g_trustedTable.size = sizeof(lcn_trusted_qt_host_v1_t);
    g_trustedTable.version = LCN_TRUSTED_QT_HOST_VERSION;
    g_trustedTable.host_ctx = &hostState;
    g_trustedTable.run_on_main = &runOnMainHook;
    g_trustedTable.register_engine_setup = &tableRegisterEngineSetup;
    g_trustedTable.register_view_surface_hooks = &tableRegisterSurfaceHooks;
    g_trustedTable.allow_view_window = &tableAllowViewWindow;
    g_trustedTable.refuse_view_drops = &tableRefuseViewDrops;
#if LCN_QT_HOST_WITH_WIDGETS
    g_trustedTable.trust_dialog = &tableTrustDialog;
    g_trustedTable.register_channel_handler = &tableRegisterChannelHandler;
    g_trustedTable.register_trusted_dialog_observer = &tableRegisterTrustedDialogObserver;
#else
    g_trustedTable.trust_dialog = nullptr;
    g_trustedTable.register_channel_handler = &tableRegisterChannelHandler;
    g_trustedTable.register_trusted_dialog_observer = nullptr;
#endif
    g_activeHost = &hostState;
    hostState.appAlive.store(true, std::memory_order_release);
    setQmlAdapterHostAlive(true);

#if defined(__linux__) && !LCN_QT_HOST_WITH_WIDGETS
    // Wire Form A view-host channel client & Wayland presenter as default view-host handlers [Q3-C7].
    FormAViewHost formAHost;
    auto formAEngineSetup = [](void* user, const char* mod, void* eng) {
        static_cast<FormAViewHost*>(user)->onEngineSetup(mod, static_cast<QQmlEngine*>(eng));
    };
    auto formAMount
        = [](void* user, const lcn_view_surface_info_t* info) { static_cast<FormAViewHost*>(user)->onMount(info); };
    auto formAWithdraw
        = [](void* user, const lcn_view_surface_info_t* info) { static_cast<FormAViewHost*>(user)->onWithdraw(info); };
    auto formAChannel = [](void* user, const char* ch, const char* pm, const char* pi, int fd) {
        static_cast<FormAViewHost*>(user)->onChannelFromMemberThread(ch, pm, pi, fd);
    };
    (void)registerAdapterEngineSetup(formAEngineSetup, &formAHost);
    (void)registerAdapterSurfaceHooks(formAMount, formAWithdraw, &formAHost);
    (void)tableRegisterChannelHandler(&hostState, formAChannel, &formAHost);
#endif

  // 7. Start the `lcn_member_run` worker thread from `QTimer::singleShot(0, &app, ...)` so an
  //    immediate member exit cannot race ahead of `app.exec()` [Q2-C3].
    std::atomic<int> memberRc{0};
    std::atomic<bool> memberDone{false};
    std::atomic<bool> workerStarted{false};
    std::thread worker;

    auto startWorker = [&]() {
        if (workerStarted.exchange(true, std::memory_order_acq_rel)) return;
        worker = std::thread([&]() {
            const int rc = lcn_member_run(member);
            memberRc.store(rc, std::memory_order_release);
            memberDone.store(true, std::memory_order_release);
            QMetaObject::invokeMethod(&app, &QCoreApplication::quit, Qt::QueuedConnection);
        });
    };

    QTimer::singleShot(0, &app, startWorker);

    (void)app.exec();

    // [Q2-R2] If `QCoreApplication::quit()` ran before `lcn_member_run` finished (or even before
    // `singleShot(0)` fired), keep servicing the GUI event loop until `memberDone` becomes true so
    // `lcn_member_run`'s `run_on_main` callbacks (`_MODULE_destroy`, etc.) never deadlock while
    // the GUI thread waits in `worker.join()`.
    startWorker();
    drainGuiEventsUntilDone(memberDone);

    hostState.appAlive.store(false, std::memory_order_release);
    setQmlAdapterHostAlive(false);

    if (worker.joinable()) {
        worker.join();
    }

#if defined(__linux__) && !LCN_QT_HOST_WITH_WIDGETS
    (void)tableRegisterChannelHandler(&hostState, nullptr, nullptr);
    (void)registerAdapterSurfaceHooks(nullptr, nullptr, nullptr);
    (void)registerAdapterEngineSetup(nullptr, nullptr);
#endif

    g_activeHost = nullptr;
    lcn_member_free(member);
    unbindFn();
    lcn_tn_free(hostState.trustedList);

    return memberDone.load(std::memory_order_acquire) ? memberRc.load(std::memory_order_acquire) : 0;
}

}  // namespace lcn::qt_host
