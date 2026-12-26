#include "QtHostApp.hpp"

#include "HostPaths.hpp"
#include "MemberIdentity.hpp"
#include "QmlAdapter.hpp"
#if LCN_QT_HOST_WITH_WIDGETS
#include "EmbedderPolicy.hpp"
#include "FormBSurfaceRegistry.hpp"
#include <lcn/form_b_host.h>
#include <lcn/qt/TrustedDialog.h>
#include <QApplication>
#include <QDialog>
#else
#include <QGuiApplication>
#if defined(__linux__)
#include "FormAViewHost.hpp"
#include "view/FormAHostServices.hpp"
#endif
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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace {

#if LCN_MEMBER_API_VERSION < 3
#error "logos-qt-host Q4 requires LCN_MEMBER_API_VERSION >= 3 (logos-core-nim C3)"
#endif

struct HostState;

struct MemberSlot {
    HostState* host = nullptr;
    std::uint64_t memberSeq = 0;  // 0 in solo mode; >= 1 from C3 group_add_member
    std::string module;           // Runtime-authenticated module name
    std::string instanceId;       // Runtime-authenticated instance ID
    std::atomic<int> loadKind{-1};  // -1 = unchecked, LCN_SC_STUB, LCN_SC_TRUSTED_NATIVE
    std::atomic<bool> alive{true};
    bool inGroupMode = false;
};

struct HostState {
    lcn_tn_list* trustedList = nullptr;
    void* adapterHandle = nullptr;
    std::atomic<bool> appAlive{false};

    // Leaf mutex protecting ONLY `membersBySeq` — NEVER held across Qt GUI dispatches,
    // `lcn_sc_check`, `dlopen`, or blocking I/O [G1220, G1225].
    std::mutex membersMu;
    std::unordered_map<std::uint64_t, std::shared_ptr<MemberSlot>> membersBySeq;

    std::mutex channelMu;
    lcn_host_channel_fn channelFn = nullptr;
    void* channelUser = nullptr;

#if LCN_QT_HOST_WITH_WIDGETS
    lcn_trusted_dialog_observer_fn dialogObserverFn = nullptr;
    void* dialogObserverUser = nullptr;
    int openTrustedDialogs = 0;
    lcn::qt_host::FormBSurfaceRegistry* surfaceRegistry = nullptr;
#endif
};

thread_local MemberSlot* g_tlsCurrentMemberSlot = nullptr;

class ScopedMemberSlot final {
public:
    explicit ScopedMemberSlot(MemberSlot* slot) : prev_(g_tlsCurrentMemberSlot) { g_tlsCurrentMemberSlot = slot; }
    ~ScopedMemberSlot() { g_tlsCurrentMemberSlot = prev_; }

    ScopedMemberSlot(const ScopedMemberSlot&) = delete;
    ScopedMemberSlot& operator=(const ScopedMemberSlot&) = delete;

private:
    MemberSlot* prev_ = nullptr;
};

MemberSlot* resolveCurrentMemberSlot()
{
    // [C3-C6, G1220] Prefer the authoritative Runtime/kit-provided member host_data first.
    if (void* raw = lcn_current_member_host_data(); raw != nullptr) {
        return static_cast<MemberSlot*>(raw);
    }
    return g_tlsCurrentMemberSlot;
}

bool qtHostResolveCurrentMember(lcn::qt_host::CurrentMemberInfo& out)
{
    MemberSlot* slot = resolveCurrentMemberSlot();
    if (slot == nullptr) return false;
    out.memberSeq = slot->memberSeq;
    out.module = slot->module;
    out.instanceId = slot->instanceId;
    out.loadKind = slot->loadKind.load(std::memory_order_acquire);
    out.opaqueSlot = slot;
    out.inGroupMode = slot->inGroupMode;
    return true;
}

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
#if defined(_WIN32)
    std::wstring wbuf(32768u, L'\0');
    const DWORD n = ::GetModuleFileNameW(nullptr, wbuf.data(), static_cast<DWORD>(wbuf.size()));
    if (n == 0 || n >= wbuf.size()) return {};
    wbuf.resize(n);
    const int need = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wbuf.data(), static_cast<int>(wbuf.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string utf8(static_cast<std::size_t>(need), '\0');
    if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wbuf.data(), static_cast<int>(wbuf.size()), utf8.data(),
            need, nullptr, nullptr)
        <= 0) {
        return {};
    }
    return utf8;
#else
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
#endif
}

void writeReason(char* reason, size_t reasonCap, const char* msg)
{
    if (reason == nullptr || reasonCap == 0) return;
    std::snprintf(reason, reasonCap, "%s", msg != nullptr ? msg : "");
}

// Per-member `before_load` hook: receives `MemberSlot*` in BOTH solo and `--group` mode
// [TRUSTED-NATIVE.md §3, G1152, G1221, Q4-C1].
int memberBeforeLoadHook(void* hostData, const char* module, const char* hashSuite, const uint8_t* digest,
    size_t digestLen, const char* /*path*/, char* reason, size_t reasonCap)
{
    auto* slot = static_cast<MemberSlot*>(hostData);
    if (slot == nullptr || slot->host == nullptr) {
        writeReason(reason, reasonCap, "missing host member slot");
        return -1;
    }
    if (slot->inGroupMode) {
        if (module == nullptr || slot->module != module) {
            slot->loadKind.store(-1, std::memory_order_release);
            writeReason(reason, reasonCap, "authenticated group member module mismatch");
            return -1;
        }
    }
    lcn_sc_kind kind = LCN_SC_STUB;
    const int rc
        = lcn_sc_check(slot->host->trustedList, module, hashSuite, digest, digestLen, &kind, reason, reasonCap);
    if (rc != 0) {
        slot->loadKind.store(-1, std::memory_order_release);
        return rc;
    }
    if (!slot->inGroupMode && slot->module.empty() && module != nullptr) {
        slot->module = module;
    }
    slot->loadKind.store(static_cast<int>(kind), std::memory_order_release);
    return 0;
}

// Compile-time signature check against liblcn_member's hook typedef (TRUSTED-NATIVE.md §3).
[[maybe_unused]] const lcn_member_before_load_fn kBeforeLoadSigCheck = &memberBeforeLoadHook;

// Per-member `run_on_main` hook: receives `MemberSlot*` in BOTH solo and `--group` mode [Q4-C1].
void memberRunOnMainHook(void* hostData, void (*fn)(void*), void* arg)
{
    if (fn == nullptr) return;
    auto* slot = static_cast<MemberSlot*>(hostData);
    QCoreApplication* app = QCoreApplication::instance();
    if (app == nullptr) {
        ScopedMemberSlot guard(slot);
        fn(arg);
        return;
    }
    if (QThread::currentThread() == app->thread()) {
        ScopedMemberSlot guard(slot);
        fn(arg);
        return;
    }
    // [Q2-R2] Refuse cross-thread BlockingQueuedConnection once GUI drain has completed so
    // `liblcn_member`'s `onMain` check terminates cleanly instead of blocking forever.
    if (slot != nullptr && slot->host != nullptr && !slot->host->appAlive.load(std::memory_order_acquire)) {
        return;
    }
    QMetaObject::invokeMethod(
        app,
        [slot, fn, arg]() {
            ScopedMemberSlot guard(slot);
            fn(arg);
        },
        Qt::BlockingQueuedConnection);
}

[[maybe_unused]] const lcn_member_run_on_main_fn kRunOnMainSigCheck = &memberRunOnMainHook;

// Per-member `on_channel` hook: receives `MemberSlot*` in BOTH solo and `--group` mode [Q4-C1].
void memberOnChannelHook(void* hostData, const char* channel, const char* peerModule, const char* peerInstance, int fd)
{
    auto* slot = static_cast<MemberSlot*>(hostData);
    HostState* st = slot != nullptr ? slot->host : nullptr;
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
#if defined(_WIN32)
        ::_close(fd);
#else
        ::close(fd);
#endif
    }
}

[[maybe_unused]] const lcn_member_channel_fn kOnChannelSigCheck = &memberOnChannelHook;

// [Q4-C1] Separate `lcn_trusted_qt_host_v1_t::run_on_main` taking `HostState*` — NEVER shares
// `&memberRunOnMainHook` (`MemberSlot*`) and NEVER pushes `HostState*` onto `ScopedMemberSlot`!
void tableRunOnMain(void* hostCtx, void (*fn)(void*), void* arg)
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
    const auto* st = static_cast<const HostState*>(hostCtx);
    if (st != nullptr && !st->appAlive.load(std::memory_order_acquire)) {
        return;
    }
    QMetaObject::invokeMethod(app, [fn, arg]() { fn(arg); }, Qt::BlockingQueuedConnection);
}

// `lcn_group_hooks_t::on_member_add`: runs on `lcn_group_run`'s control-socket thread [G1220].
int onMemberAddHook(void* groupData, uint64_t memberSeq, const char* module, const char* instance,
    lcn_member_hooks_t* outHooks, char* reason, size_t reasonCap)
{
    auto* host = static_cast<HostState*>(groupData);
    if (host == nullptr || outHooks == nullptr) {
        writeReason(reason, reasonCap, "invalid group host context");
        return -1;
    }
    if (memberSeq == 0u || module == nullptr || module[0] == '\0' || instance == nullptr || instance[0] == '\0') {
        writeReason(reason, reasonCap, "missing group member identity");
        return -1;
    }

    auto slot = std::make_shared<MemberSlot>();
    slot->host = host;
    slot->memberSeq = memberSeq;
    slot->module = module;
    slot->instanceId = instance;
    slot->inGroupMode = true;

    MemberSlot* rawSlot = slot.get();
    {
        std::lock_guard<std::mutex> lock(host->membersMu);
        if (host->membersBySeq.find(memberSeq) != host->membersBySeq.end()) {
            writeReason(reason, reasonCap, "duplicate group member_seq");
            return -1;
        }
        host->membersBySeq.emplace(memberSeq, std::move(slot));
    }

    outHooks->flags = LCN_MEMBER_RETURN | LCN_MEMBER_SHARED;
    outHooks->host_data = rawSlot;
    outHooks->before_load = &memberBeforeLoadHook;
    outHooks->run_on_main = &memberRunOnMainHook;
    outHooks->on_channel = &memberOnChannelHook;
    return 0;
}

[[maybe_unused]] const lcn_group_member_add_fn kOnMemberAddSigCheck = &onMemberAddHook;

// `lcn_group_hooks_t::on_member_remove`: runs after a member's `lcn_member_run` thread exits
// (including on init failure or per-member carrier loss) [G1220, G1225, Q4-C3].
void onMemberRemoveHook(void* groupData, uint64_t memberSeq, void* /*memberHostData*/, int /*exitStatus*/)
{
    auto* host = static_cast<HostState*>(groupData);
    if (host == nullptr) return;

    std::shared_ptr<MemberSlot> slot;
    {
        std::lock_guard<std::mutex> lock(host->membersMu);
        const auto it = host->membersBySeq.find(memberSeq);
        if (it != host->membersBySeq.end()) {
            slot = std::move(it->second);
            host->membersBySeq.erase(it);
        }
    }
    if (!slot) return;
    slot->alive.store(false, std::memory_order_release);

    if (host->appAlive.load(std::memory_order_acquire)) {
        if (QCoreApplication* app = QCoreApplication::instance(); app != nullptr) {
            // Capture `slot` by `std::shared_ptr<MemberSlot>` so its memory remains valid until
            // this GUI-thread cleanup finishes (zero UAF on racing join/leave!) [G1225, Q4-C3].
            QMetaObject::invokeMethod(
                app,
                [host, slot = std::move(slot), memberSeq]() {
                    lcn::qt_host::qmlAdapterOnMemberRemoved(memberSeq);
#if LCN_QT_HOST_WITH_WIDGETS
                    if (host->surfaceRegistry != nullptr) {
                        host->surfaceRegistry->onEmbedderEnded(slot.get());
                        host->surfaceRegistry->withdrawViewsByMember(slot.get());
                    }
#else
                    (void)host;
#endif
                },
                Qt::QueuedConnection);
        }
    }
}

[[maybe_unused]] const lcn_group_member_remove_fn kOnMemberRemoveSigCheck = &onMemberRemoveHook;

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

extern "C" LCN_QT_HOST_API const lcn_trusted_qt_host_v1_t* lcn_trusted_qt_host_v1(void)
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
  // 1. Parse host CLI args strictly before constructing Qt or calling lcn_host_start [Q2-C3, G1220].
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

    bool sawGroup = false;
    bool sawSandbox = false;
    for (int i = 1; i < argc && argv != nullptr; ++i) {
        if (argv[i] == nullptr) continue;
        const std::string_view arg(argv[i]);
        if (startsWith(arg, "-qmljsdebugger=")) {
            qtArgv.push_back(argv[i]);
            continue;
        }
        if (arg == "--group") {
#if !LCN_QT_HOST_WITH_WIDGETS
            std::fprintf(stderr, "%s: --group is not supported by lcn-qt-view-host\n", memberArgv[0]);
            return 2;
#else
            sawGroup = true;
            memberArgv.push_back(argv[i]);
            continue;
#endif
        }
        if (arg == "--sandbox") {
            sawSandbox = true;
            memberArgv.push_back(argv[i]);
            continue;
        }
        if (arg == "--allow-core-dumps" || startsWith(arg, "--parent=")) {
            memberArgv.push_back(argv[i]);
            continue;
        }
#if defined(_WIN32)
        // [P6-C1] On Windows, HostSupervisor passes inherited handles via CLI flags to
        // `lcn_host_start` (never forwarded to `qtArgv`, and strictly rejected on POSIX).
        if (startsWith(arg, "--parent-handle=") || startsWith(arg, "--carrier=") || startsWith(arg, "--lock=")
            || startsWith(arg, "--listener=") || startsWith(arg, "--system=")) {
            memberArgv.push_back(argv[i]);
            continue;
        }
#endif
        std::fprintf(stderr, "%s: unknown argument: %s\n", memberArgv[0], argv[i]);
        return 2;
    }
    if (sawGroup && sawSandbox) {
        std::fprintf(stderr, "%s: --group cannot be combined with --sandbox\n", memberArgv[0]);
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

#if !LCN_QT_HOST_WITH_WIDGETS
    if (fds.group != 0) {
        std::fprintf(stderr, "%s: --group is not supported by lcn-qt-view-host\n", memberArgv[0]);
        return 2;
    }
#endif
    if (fds.group != 0 && fds.sandbox != 0) {
        std::fprintf(stderr, "%s: --group cannot be combined with --sandbox\n", memberArgv[0]);
        return 2;
    }

  // 3. Load publisher-owned trust files beside our executable BEFORE sandbox lockdown [G1153, G1222].
  //    Defense-in-depth [B1 §0.3 #3]: `lcn-qt-view-host` ONLY ever runs format-1 view stubs,
  //    never trusted-native modules, so it always passes `trustedList = nullptr` and ignores any
  //    sibling `trusted-native.list` even when both hosts sit in `<prefix>/bin/`.
    HostState hostState{};
    char errBuf[512];
    errBuf[0] = '\0';
#if LCN_QT_HOST_WITH_WIDGETS
    if (lcn_tn_load_beside_program(&hostState.trustedList, errBuf, sizeof(errBuf)) != 0) {
        std::fprintf(stderr, "%s: trusted-native list error: %s\n", memberArgv[0], errBuf);
        return 70;
    }
    EmbedderPolicy embedderPolicy{};
    std::string policyErr;
    if (!EmbedderPolicy::loadBesideProgram(embedderPolicy, policyErr)) {
        std::fprintf(stderr, "%s: embedder-module error: %s\n", memberArgv[0], policyErr.c_str());
        lcn_tn_free(hostState.trustedList);
        return 70;
    }
#else
    hostState.trustedList = nullptr;
#endif

  // 4. Resolve executable folder, bundle-local Qt paths, optional beside-program embedder name,
  //    and load our private zero-Qt `liblcn_qml_adapter` shim by full path BEFORE `lcn_member_sandbox`
  //    [Q2-C1, B1-C4, B1 §0.3 #1/#2].
    const std::string selfPath = executableRealPath();
    if (selfPath.empty()) {
        std::fprintf(stderr, "%s: cannot determine executable path\n", memberArgv[0]);
        lcn_tn_free(hostState.trustedList);
        return 70;
    }
    const std::string_view fallbackQmlDir =
#ifdef LCN_QT_QML_DIR
        LCN_QT_QML_DIR;
#else
        "";
#endif
    const std::string_view fallbackPluginsDir =
#ifdef LCN_QT_PLUGINS_DIR
        LCN_QT_PLUGINS_DIR;
#else
        "";
#endif
    const ResolvedHostPaths hostPaths = resolveHostPaths(selfPath, fallbackQmlDir, fallbackPluginsDir);
    // [G1153, B1 §0.3 #2, W0A-R2] Custom embedder display names come strictly from beside-program
    // `embedder-name.txt` / macOS `Contents/Info.plist`, never from `argv` or environment.
    if (auto besideName = resolveBesideEmbedderName(selfPath); besideName.has_value()) {
        embedderName = std::move(*besideName);
    }

    using BindFn = int (*)(const lcn_qml_adapter_host_vtable_t*);
    using UnbindFn = void (*)();
    BindFn bindFn = nullptr;
    UnbindFn unbindFn = nullptr;
#if defined(_WIN32)
    {
        std::string winAdapter = hostPaths.adapterPath;
        for (char& c : winAdapter) {
            if (c == '/') c = '\\';
        }
        const int need = ::MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, winAdapter.data(), static_cast<int>(winAdapter.size()), nullptr, 0);
        std::wstring adapterPathW(need > 0 ? static_cast<std::size_t>(need) : 0u, L'\0');
        if (need <= 0
            || ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, winAdapter.data(),
                   static_cast<int>(winAdapter.size()), adapterPathW.data(), need)
                <= 0) {
            std::fprintf(stderr, "%s: invalid UTF-8 adapter path: %s\n", memberArgv[0], hostPaths.adapterPath.c_str());
            lcn_tn_free(hostState.trustedList);
            return 70;
        }
        HMODULE mod = ::LoadLibraryExW(
            adapterPathW.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (mod == nullptr) {
            std::fprintf(stderr, "%s: failed to load %s (win32 error %lu)\n", memberArgv[0],
                hostPaths.adapterPath.c_str(), static_cast<unsigned long>(::GetLastError()));
            lcn_tn_free(hostState.trustedList);
            return 70;
        }
        hostState.adapterHandle = static_cast<void*>(mod);
        FARPROC symBind = ::GetProcAddress(mod, "lcn_qml_adapter_bind_host");
        FARPROC symUnbind = ::GetProcAddress(mod, "lcn_qml_adapter_unbind_host");
        if (symBind == nullptr || symUnbind == nullptr) {
            std::fprintf(stderr, "%s: adapter shim missing bind symbols\n", memberArgv[0]);
            lcn_tn_free(hostState.trustedList);
            return 70;
        }
        bindFn = reinterpret_cast<BindFn>(reinterpret_cast<void*>(symBind));
        unbindFn = reinterpret_cast<UnbindFn>(reinterpret_cast<void*>(symUnbind));
    }
#else
    hostState.adapterHandle = ::dlopen(hostPaths.adapterPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (hostState.adapterHandle == nullptr) {
        std::fprintf(stderr, "%s: failed to load %s: %s\n", memberArgv[0], hostPaths.adapterPath.c_str(), ::dlerror());
        lcn_tn_free(hostState.trustedList);
        return 70;
    }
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
#endif

    setCurrentMemberResolver(&qtHostResolveCurrentMember);

    AdapterHostConfig adapterCfg{};
    adapterCfg.appLibDir = hostPaths.appLibDir;
    const lcn_qml_adapter_host_vtable_t* vtable = initQmlAdapterHost(adapterCfg);
    if (bindFn(vtable) != 0) {
        std::fprintf(stderr, "%s: failed to bind QML adapter host vtable\n", memberArgv[0]);
        setCurrentMemberResolver(nullptr);
        lcn_tn_free(hostState.trustedList);
        return 70;
    }

  // 5. Solo vs Group setup before constructing Qt [Q2-C4, B1-C4, HOST-PROGRAM.md §9, §10, G1220].
    std::shared_ptr<MemberSlot> soloSlot;
    lcn_member_t* soloMember = nullptr;
    lcn_member_hooks_t baseHooks{};
    baseHooks.size = sizeof(baseHooks);
    baseHooks.before_load = &memberBeforeLoadHook;
    baseHooks.run_on_main = &memberRunOnMainHook;
    baseHooks.on_channel = &memberOnChannelHook;

    if (fds.group == 0) {
        soloSlot = std::make_shared<MemberSlot>();
        soloSlot->host = &hostState;
        soloSlot->memberSeq = 0;
        soloSlot->inGroupMode = false;

        baseHooks.flags = LCN_MEMBER_RETURN;
        baseHooks.host_data = soloSlot.get();

        soloMember = lcn_member_new(&fds, &baseHooks, errBuf, sizeof(errBuf));
        if (soloMember == nullptr) {
            std::fprintf(stderr, "%s: lcn_member_new failed: %s\n", memberArgv[0], errBuf);
            unbindFn();
            setCurrentMemberResolver(nullptr);
            lcn_tn_free(hostState.trustedList);
            return 70;
        }

        if (fds.sandbox != 0) {
            const std::vector<std::string> roStrings = buildSandboxExtraReadOnly(hostPaths);
            std::vector<const char*> roPtrs;
            roPtrs.reserve(roStrings.size());
            for (const std::string& s : roStrings) roPtrs.push_back(s.c_str());

            lcn_sandbox_extra_t extra{};
            extra.size = sizeof(extra);
            extra.read_only = roPtrs.empty() ? nullptr : roPtrs.data();
            extra.read_only_len = roPtrs.size();
            extra.keep_fds = nullptr;
            extra.keep_fds_len = 0;

            if (lcn_member_sandbox(soloMember, &extra, errBuf, sizeof(errBuf)) != 0) {
                std::fprintf(stderr, "%s: lcn_member_sandbox failed: %s\n", memberArgv[0], errBuf);
                lcn_member_free(soloMember);
                unbindFn();
                setCurrentMemberResolver(nullptr);
                lcn_tn_free(hostState.trustedList);
                return 70;
            }
        }
    } else {
        baseHooks.flags = LCN_MEMBER_RETURN | LCN_MEMBER_SHARED;
        baseHooks.host_data = nullptr;  // Set per-member in `onMemberAddHook`
    }

    // Qt's messages, a view's refused window and its console among them, go to stderr, which the daemon keeps with the
    // module's own lines. Without a console Qt gives them to the journal on Linux and to a debugger on Windows. It
    // reads this once, at its first message. (On macOS they go to stderr as well as to the system's log in any case.)
    if (!qEnvironmentVariableIsSet("QT_FORCE_STDERR_LOGGING")) qputenv("QT_FORCE_STDERR_LOGGING", "1");

    // 6. Initialize LcnQt::guard process settings in the exact order mandated by guard/README.md
    //    and PRESENTATION-PROFILE.md §3 & §7.6.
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
    if (!hostPaths.resolvedQmlDir.empty()) {
        qputenv("QML2_IMPORT_PATH", hostPaths.resolvedQmlDir.c_str());
    } else {
        qunsetenv("QML2_IMPORT_PATH");
    }
    if (!hostPaths.resolvedPluginsDir.empty()) {
        qputenv("QT_PLUGIN_PATH", hostPaths.resolvedPluginsDir.c_str());
    } else {
        qunsetenv("QT_PLUGIN_PATH");
    }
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
    // [PRESENTATION-PROFILE.md §7.6 rule 4, G1225, Q4-C6] Fail closed if the combined shortcut
    // context matcher cannot be installed before any QML loads!
    if (!lcn::qt::sandbox::installCombinedShortcutMatcher()) {
        std::fprintf(stderr, "%s: failed to install combined shortcut matcher\n", memberArgv[0]);
        if (soloMember != nullptr) lcn_member_free(soloMember);
        unbindFn();
        setCurrentMemberResolver(nullptr);
        lcn_tn_free(hostState.trustedList);
        return 70;
    }
    setQmlAdapterShortcutMatcherReady(true);
    lcn::qt::sandbox::refuseViewWindows();

    // Worker lifecycle atomics declared before `FormBSurfaceRegistry` so `on_quit_requested`
    // gates `QEvent::Quit` interception on `!workerDone` [Q4-C3].
    std::atomic<int> workerRc{0};
    std::atomic<bool> workerDone{false};
    std::atomic<bool> workerStarted{false};
    std::thread worker;

#if LCN_QT_HOST_WITH_WIDGETS
    FormBSurfaceRegistry surfaceRegistry(hostState.trustedList, std::move(embedderPolicy), &workerDone);
    hostState.surfaceRegistry = &surfaceRegistry;
    (void)registerAdapterFormBSurfaceSink(&surfaceRegistry);
    surfaceRegistry.publishGlobalTable();
#endif

    // Populate single-image trusted host table [Q2-C1, §4 Q3, Q4-C1].
    g_trustedTable.size = sizeof(lcn_trusted_qt_host_v1_t);
    g_trustedTable.version = LCN_TRUSTED_QT_HOST_VERSION;
    g_trustedTable.host_ctx = &hostState;
    g_trustedTable.run_on_main = &tableRunOnMain;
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
    (void)registerAdapterHostServicesFactory(
        [&formAHost](const std::string&, QQmlEngine* eng) { return view::createFormAHostServices(&formAHost, eng); });
    (void)tableRegisterChannelHandler(&hostState, formAChannel, &formAHost);
#endif

    // 7. Start the `lcn_member_run` / `lcn_group_run` worker thread from `QTimer::singleShot(0, &app, ...)`
    //    so an immediate exit cannot race ahead of `app.exec()` [Q2-C3, Q4-C3].
    auto startWorker = [&]() {
        if (workerStarted.exchange(true, std::memory_order_acq_rel)) return;
        worker = std::thread([&]() {
            int rc = 0;
            if (fds.group != 0) {
                lcn_group_hooks_t groupHooks{};
                groupHooks.size = sizeof(groupHooks);
                groupHooks.group_data = &hostState;
                groupHooks.on_member_add = &onMemberAddHook;
                groupHooks.on_member_remove = &onMemberRemoveHook;
                char groupErr[512] = "";
                rc = lcn_group_run(&fds, &baseHooks, &groupHooks, groupErr, sizeof(groupErr));
                if (rc < 0) {
                    std::fprintf(stderr, "%s: lcn_group_run failed: %s\n", memberArgv[0], groupErr);
                    rc = 70;
                }
            } else {
                rc = lcn_member_run(soloMember);
            }
            workerRc.store(rc, std::memory_order_release);
            // [Q4-C3] Set `workerDone` BEFORE posting `app.exit(0)` (never `&QCoreApplication::quit`,
            // which would be swallowed by `on_quit_requested`!) so `app.exec()` always unwinds!
            workerDone.store(true, std::memory_order_release);
            QMetaObject::invokeMethod(&app, [&app]() { app.exit(0); }, Qt::QueuedConnection);
        });
    };

    QTimer::singleShot(0, &app, startWorker);

    (void)app.exec();

    // [Q2-R2] Keep servicing the GUI event loop until `workerDone` becomes true so `run_on_main`
    // callbacks during last-member release never deadlock while waiting for `worker`.
    startWorker();
    drainGuiEventsUntilDone(workerDone);

    if (worker.joinable()) {
        worker.join();
    }

    // [Q4-R2] Close `appAlive` immediately after `worker.join()` (BEFORE final event pump & drain)
    // so lingering background threads calling `tableRunOnMain` cannot enter BlockingQueuedConnection
    // after the Qt event loop stops pumping permanently.
    hostState.appAlive.store(false, std::memory_order_release);
    setQmlAdapterHostAlive(false);

    // [Q4-C3] Pump posted events (including any `on_member_remove` GUI cleanups queued right before
    // `lcn_group_run` returned) BEFORE draining G1109 deferred deletions and shutting down Qt!
    QCoreApplication::sendPostedEvents(nullptr, 0);
    QCoreApplication::processEvents();

#if LCN_QT_HOST_WITH_WIDGETS
    surfaceRegistry.drainDeferredDeletions(250);
    surfaceRegistry.unpublishGlobalTable();
    (void)registerAdapterFormBSurfaceSink(nullptr);
    hostState.surfaceRegistry = nullptr;
#endif

#if defined(__linux__) && !LCN_QT_HOST_WITH_WIDGETS
    (void)tableRegisterChannelHandler(&hostState, nullptr, nullptr);
    (void)registerAdapterHostServicesFactory({});
    (void)registerAdapterSurfaceHooks(nullptr, nullptr, nullptr);
    (void)registerAdapterEngineSetup(nullptr, nullptr);
#endif

    g_activeHost = nullptr;
    setQmlAdapterShortcutMatcherReady(false);
    setCurrentMemberResolver(nullptr);
    if (soloMember != nullptr) {
        lcn_member_free(soloMember);
    }
    unbindFn();
    lcn_tn_free(hostState.trustedList);

    return workerDone.load(std::memory_order_acquire) ? workerRc.load(std::memory_order_acquire) : 0;
}

}  // namespace lcn::qt_host
