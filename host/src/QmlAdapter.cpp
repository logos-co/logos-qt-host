#include "QmlAdapter.hpp"

#include "CborMin.hpp"
#include "MemberIdentity.hpp"
#include "QtViewConfigRoots.hpp"
#include "ViewFiles.hpp"
#include "view/ContractDesc.hpp"
#include "view/Surface.hpp"
#include "view/ViewContext.hpp"

#include <logos/sdk/provider.hpp>

#include <lcn/stubcheck.h>
#include <lcn/viewstub.h>
#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/ViewDrops.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QString>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lcn::qt_host {
namespace {

inline constexpr std::size_t kMaxTlsErrorModules = 64u;

// Valid non-system runtime module name: delegated to `liblcn_viewstub`'s canonical checker so
// `_call_`/`_publish_` and all 5,510 name rules match `logos-sdk-common` (RUNTIME l.284-285,
// INTERFACE l.252, Q2-C6).
bool isValidViewModuleName(const char* name)
{
    if (name == nullptr) return false;
    return lcn_vs_check_module_name(name, 0, nullptr, 0) == 0;
}

// Clips `msg` to at most `maxBytes` bytes on a UTF-8 codepoint boundary so `logos_result_t.message`
// is never truncated mid-character into invalid UTF-8 [SPEC INTERFACE §5.1, Q2-R3].
std::string clipUtf8ToMaxBytes(std::string msg, std::size_t maxBytes)
{
    if (msg.size() <= maxBytes) return msg;
    if (maxBytes == 0u) return {};
    std::size_t end = maxBytes;
    // Back up over any trailing UTF-8 continuation bytes (`10xxxxxx`).
    while (end > 0u && (static_cast<unsigned char>(msg[end - 1u]) & 0xC0u) == 0x80u) {
        --end;
    }
    if (end == 0u) return {};
    // Inspect the lead byte at `end - 1` and drop it if its full sequence extends past `maxBytes`.
    const unsigned char lead = static_cast<unsigned char>(msg[end - 1u]);
    std::size_t seqLen = 1u;
    if ((lead & 0x80u) == 0x00u) {
        seqLen = 1u;
    } else if ((lead & 0xE0u) == 0xC0u) {
        seqLen = 2u;
    } else if ((lead & 0xF0u) == 0xE0u) {
        seqLen = 3u;
    } else if ((lead & 0xF8u) == 0xF0u) {
        seqLen = 4u;
    } else {
        // Invalid lead byte at cut boundary: drop it.
        msg.resize(end - 1u);
        return msg;
    }
    const std::size_t leadPos = end - 1u;
    if (leadPos + seqLen <= maxBytes) {
        msg.resize(leadPos + seqLen);
    } else {
        msg.resize(leadPos);
    }
    return msg;
}

struct TlsErrorStore {
    std::deque<std::string> order;
    std::unordered_map<std::string, std::string> messages;

    const char* store(const std::string& module, std::string msg)
    {
        msg = clipUtf8ToMaxBytes(std::move(msg), LOGOS_ERROR_MESSAGE_MAX_LEN);
        auto it = messages.find(module);
        if (it != messages.end()) {
            it->second = std::move(msg);
            return it->second.c_str();
        }
        while (messages.size() >= kMaxTlsErrorModules && !order.empty()) {
            messages.erase(order.front());
            order.pop_front();
        }
        order.push_back(module);
        auto [ins, _] = messages.emplace(module, std::move(msg));
        return ins->second.c_str();
    }
};

thread_local TlsErrorStore g_tlsErrors;

logos_result_t makeStaticError(logos_error_code_t code, const char* msg)
{
    logos_result_t r{};
    r.code = code;
    r.message = msg;
    r.detail = nullptr;
    r.detail_len = 0;
    return r;
}

logos_result_t makeModuleError(const std::string& module, logos_error_code_t code, std::string msg)
{
    logos_result_t r{};
    r.code = code;
    r.message = g_tlsErrors.store(module, std::move(msg));
    r.detail = nullptr;
    r.detail_len = 0;
    return r;
}

logos_result_t makeOk()
{
    logos_result_t r{};
    r.code = LOGOS_OK;
    r.message = nullptr;
    r.detail = nullptr;
    r.detail_len = 0;
    return r;
}

struct AdapterViewContext;

struct AdapterGlobalState {
    std::mutex mu;
    std::string appLibDir;
    lcn_engine_setup_fn engineSetup = nullptr;
    void* engineSetupUser = nullptr;
    lcn_view_mount_fn onMount = nullptr;
    lcn_view_withdraw_fn onWithdraw = nullptr;
    void* surfaceUser = nullptr;
    IFormBSurfaceSink* formBSink = nullptr;
    HostServicesFactory hostServicesFactory;
    RouteSessionFactory routeSessionFactory;
    std::unordered_map<ViewInstanceKey, AdapterViewContext*, ViewInstanceKeyHash> activeContexts;
};

AdapterGlobalState& globalState()
{
    static AdapterGlobalState s;
    return s;
}

struct AdapterViewContext {
    ViewInstanceKey key;
    void* ownerSlot = nullptr;
    std::string moduleName;
    std::string resourceFolder;
    std::string entryPath;
    std::string title;
    std::optional<std::string> iconPath;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<view::HostServices> hostServices;
    std::shared_ptr<view::IRouteSession> routeSession;
    std::unique_ptr<view::ViewContext> viewContext;
    QPointer<view::ViewContext> viewContextRef;
    std::unique_ptr<QQmlComponent> component;
    QPointer<QObject> root;
    bool mounted = false;
    bool ownedByFormBSink = false;
};

std::atomic<bool> g_hostAlive{true};
std::atomic<bool> g_shortcutMatcherReady{false};

lcn_view_surface_info_t fillSurfaceInfo(const AdapterViewContext& ctx)
{
    lcn_view_surface_info_t info{};
    info.size = sizeof(lcn_view_surface_info_t);
    info.module_name = ctx.moduleName.c_str();
    info.resource_folder = ctx.resourceFolder.c_str();
    info.entry_path = ctx.entryPath.c_str();
    info.title = ctx.title.c_str();
    info.icon_path = ctx.iconPath.has_value() ? ctx.iconPath->c_str() : nullptr;
    info.qml_engine = ctx.engine.get();
    info.root_object = ctx.root.data();
    return info;
}

template <typename Fn> bool runOnGuiThreadSync(Fn&& fn)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (app == nullptr) return false;
    if (QThread::currentThread() == app->thread()) {
        fn();
        return true;
    }
    if (!g_hostAlive.load(std::memory_order_acquire)) return false;
    return QMetaObject::invokeMethod(app, std::forward<Fn>(fn), Qt::BlockingQueuedConnection);
}

const lcn_qml_adapter_host_vtable_t kHostVtable = {
    sizeof(lcn_qml_adapter_host_vtable_t),
    LCN_QML_ADAPTER_HOST_VTABLE_VERSION,
    &qmlAdapterInitImpl,
    &qmlAdapterDestroyImpl,
};

}  // namespace

const lcn_qml_adapter_host_vtable_t* initQmlAdapterHost(const AdapterHostConfig& cfg)
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    st.appLibDir = cfg.appLibDir;
    return &kHostVtable;
}

int registerAdapterEngineSetup(lcn_engine_setup_fn fn, void* user)
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    if (fn != nullptr && st.engineSetup != nullptr) return -1;
    st.engineSetup = fn;
    st.engineSetupUser = fn != nullptr ? user : nullptr;
    return 0;
}

int registerAdapterSurfaceHooks(lcn_view_mount_fn onMount, lcn_view_withdraw_fn onWithdraw, void* user)
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    if (onMount == nullptr && onWithdraw == nullptr) {
        st.onMount = nullptr;
        st.onWithdraw = nullptr;
        st.surfaceUser = nullptr;
        return 0;
    }
    if (st.onMount != nullptr || st.onWithdraw != nullptr) return -1;
    st.onMount = onMount;
    st.onWithdraw = onWithdraw;
    st.surfaceUser = user;
    return 0;
}

int registerAdapterFormBSurfaceSink(IFormBSurfaceSink* sink)
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    if (sink == nullptr) {
        st.formBSink = nullptr;
        return 0;
    }
    if (st.formBSink != nullptr) return -1;
    st.formBSink = sink;
    return 0;
}

int registerAdapterHostServicesFactory(HostServicesFactory fn)
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    if (!fn) {
        st.hostServicesFactory = {};
        return 0;
    }
    if (st.hostServicesFactory) return -1;
    st.hostServicesFactory = std::move(fn);
    return 0;
}

void setAdapterRouteSessionFactoryForTesting(RouteSessionFactory fn)
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    st.routeSessionFactory = std::move(fn);
}

void setQmlAdapterShortcutMatcherReady(bool ready) { g_shortcutMatcherReady.store(ready, std::memory_order_release); }

bool isQmlAdapterShortcutMatcherReady() { return g_shortcutMatcherReady.load(std::memory_order_acquire); }

void setQmlAdapterHostAlive(bool alive) { g_hostAlive.store(alive, std::memory_order_release); }

void qmlAdapterOnMemberRemoved(std::uint64_t memberSeq)
{
    if (memberSeq == 0u) return;
    std::vector<AdapterViewContext*> abandoned;
    {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        for (auto it = st.activeContexts.begin(); it != st.activeContexts.end();) {
            if (it->first.memberSeq == memberSeq) {
                if (it->second != nullptr) abandoned.push_back(it->second);
                it = st.activeContexts.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (AdapterViewContext* ctx : abandoned) {
        qmlAdapterDestroyImpl(reinterpret_cast<logos_module_context_t*>(ctx), ctx->moduleName.c_str());
    }
}

std::string clipUtf8ErrorForTesting(std::string msg, std::size_t maxBytes)
{
    return clipUtf8ToMaxBytes(std::move(msg), maxBytes);
}

void resetQmlAdapterHostForTesting()
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    st.engineSetup = nullptr;
    st.engineSetupUser = nullptr;
    st.onMount = nullptr;
    st.onWithdraw = nullptr;
    st.surfaceUser = nullptr;
    st.formBSink = nullptr;
    st.hostServicesFactory = {};
    st.routeSessionFactory = {};
    st.activeContexts.clear();
    g_hostAlive.store(true, std::memory_order_release);
}

logos_result_t qmlAdapterInitImpl(
    const logos_module_init_input_t* input, logos_module_context_t** outContext, const char* module)
{
    if (outContext != nullptr) {
        *outContext = nullptr;
    }
  // Validate module name before touching any TLS or active-module map [Q2-C6].
    if (!isValidViewModuleName(module)) {
        return makeStaticError(LOGOS_ERR_INVALID_PARAMS, "lcn_qml_adapter: invalid view module name");
    }
    const std::string modName(module);

    if (input == nullptr || outContext == nullptr) {
        return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: null init input or out_context");
    }
    // [PRESENTATION-PROFILE.md §7.6 rule 4, G1225, Q4-C6] Refuse to load any view unless the
    // combined shortcut context matcher was installed cleanly at startup.
    if (!isQmlAdapterShortcutMatcherReady()) {
        return makeModuleError(
            modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: combined shortcut matcher is not installed");
    }

    // [G1221] Resolve Runtime-authenticated member identity in group mode (or test mode).
    ViewInstanceKey instanceKey{0, modName, ""};
    void* ownerSlot = nullptr;
    CurrentMemberInfo curMember{};
    if (resolveCurrentMember(curMember)) {
        ownerSlot = curMember.opaqueSlot;
        if (curMember.inGroupMode) {
            if (curMember.module != modName) {
                return makeModuleError(
                    modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: authenticated group member module name mismatch");
            }
            if (curMember.loadKind != static_cast<int>(LCN_SC_STUB)) {
                return makeModuleError(
                    modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: non-stub member cannot initialize a QML view");
            }
            instanceKey.memberSeq = curMember.memberSeq;
            instanceKey.moduleName = curMember.module;
            instanceKey.instanceId = curMember.instanceId;
        } else if (curMember.memberSeq > 0u) {
            instanceKey.memberSeq = curMember.memberSeq;
            instanceKey.instanceId = curMember.instanceId;
        }
    }
    // [SPEC INTERFACE l.2773-2776, Q2-R1] Verify ABI version and minimum struct extent before reading fields.
    constexpr std::size_t kInitExtent
        = offsetof(logos_module_init_input_t, invocation_access) + sizeof(input->invocation_access);
    if (input->abi_version != LOGOS_MODULE_INIT_ABI_VERSION || input->struct_size < kInitExtent) {
        return makeModuleError(
            modName, LOGOS_ERR_VERSION_MISMATCH, "lcn_qml_adapter: init input abi_version or struct_size mismatch");
    }
    // [SPEC INTERFACE §5.2, IFC-0986] When a Runtime Control binding is supplied, verify its
    // vtable ABI version (v5), struct_size, 32-byte `schema_root`, and required operations BEFORE
    // calling any operation through the binding (`VERSION_MISMATCH` + null context on mismatch).
    if (input->runtime_control != nullptr) {
        const auto rcChk
            = ::logos::sdk::abi_check::check_runtime_control(input->runtime_control, kExpectedRuntimeControlSchemaRoot);
        if (!rcChk) {
            return makeModuleError(modName, ::logos::sdk::to_c(rcChk.error().code),
                "lcn_qml_adapter: invalid runtime_control binding: "
                    + rcChk.error().message.value_or(std::string("validation failed")));
        }
    }
    if (input->configuration_cbor == nullptr || input->configuration_cbor_len == 0u) {
        return makeModuleError(
            modName, LOGOS_ERR_INVALID_PARAMS, "lcn_qml_adapter: missing qt_view.config configuration_cbor");
    }

  // Decode strict deterministic CBOR `logos.module_configuration.configuration_input`
  // [SPEC CONFIG §6 l.203-206, l.227; Q2-C2, Q2-R1] comparing `schema_commitment` roots before
  // decoding `qt_view.config`.
    const auto cfgRes = decodeViewConfigInput(input->configuration_cbor, input->configuration_cbor_len);
    if (!cfgRes.value.has_value()) {
        const logos_error_code_t code = cfgRes.versionMismatch ? LOGOS_ERR_VERSION_MISMATCH : LOGOS_ERR_INVALID_PARAMS;
        return makeModuleError(modName, code, "lcn_qml_adapter: invalid configuration_input: " + cfgRes.error);
    }

  // Validate resource_folder, view.cbor, entry, and optional PNG icon with O_NOFOLLOW [Q2-C2].
    auto filesRes = validateViewResourceFolder(cfgRes.value->resourceFolder);
    if (!filesRes.value.has_value()) {
        return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: invalid view resources: " + filesRes.error);
    }
    const ValidatedViewFiles& vf = *filesRes.value;

  // Run QML resource folder checks BEFORE creating any QQmlEngine (guard/README.md step 1).
    const QString qFolder = QString::fromStdString(vf.canonicalResourceFolder);
    const QString qEntry = QString::fromStdString(vf.entryAbsPath);
    const QString qMod = QString::fromStdString(modName);
    const QString refusal = lcn::qt::sandbox::refuseViewFolders(qFolder, qEntry, QString(), false, qMod);
    if (!refusal.isEmpty()) {
        return makeModuleError(
            modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: resource check refused: " + refusal.toStdString());
    }

  // Load optional paired `<resource_folder>/backend.lcnbd` and `<resource_folder>/backend.schema.cbor`
  // via openat(O_NOFOLLOW) and derive the `Logos.View 1.0` `Surface` BEFORE creating any QQmlEngine
  // [B2-C1]. Standalone views without a paired backend omit both files (`Backend.ready == false`).
    auto backendFilesRes = loadOptionalViewBackendFiles(vf.canonicalResourceFolder);
    if (!backendFilesRes.value.has_value()) {
        return makeModuleError(
            modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: invalid backend metadata: " + backendFilesRes.error);
    }
    const ViewBackendFiles& bf = *backendFilesRes.value;
    std::shared_ptr<const view::Surface> surface = view::Surface::empty();
    std::array<std::uint8_t, 32> backendContractRoot{};
    std::vector<std::uint8_t> backendSchemaCbor;
    if (bf.present) {
        auto descRes = view::ContractDescription::parseLcnbd(bf.lcnbdBytes);
        if (!descRes) {
            return makeModuleError(
                modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: invalid backend.lcnbd: " + descRes.error());
        }
        const auto& root = (*descRes)->primaryRoot;
        const bool nonZeroRoot = std::any_of(root.begin(), root.end(), [](std::uint8_t b) { return b != 0u; });
        if (!nonZeroRoot) {
            return makeModuleError(
                modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: backend.lcnbd primary document has zero root");
        }
        auto surfRes = view::Surface::build(*descRes);
        if (!surfRes) {
            return makeModuleError(
                modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: invalid backend surface: " + surfRes.error());
        }
        surface = std::move(*surfRes);
        backendContractRoot = root;
        backendSchemaCbor = bf.schemaCborBytes;
    }

  // Reserve instance key (reject duplicate active init for same instance [Q2-C6, G1221], while
  // allowing multiple distinct instances of the same view module in a shared host!) and snapshot
  // host config/hooks.
    std::string appLibDir;
    lcn_engine_setup_fn engineSetup = nullptr;
    void* engineSetupUser = nullptr;
    lcn_view_mount_fn onMount = nullptr;
    void* surfaceUser = nullptr;
    IFormBSurfaceSink* formBSink = nullptr;
    HostServicesFactory hostServicesFactory;
    RouteSessionFactory routeSessionFactory;

    auto ctx = std::make_unique<AdapterViewContext>();
    ctx->key = instanceKey;
    ctx->ownerSlot = ownerSlot;
    ctx->moduleName = modName;
    ctx->resourceFolder = vf.canonicalResourceFolder;
    ctx->entryPath = vf.entryAbsPath;
    ctx->title = vf.metadata.title;
    ctx->iconPath = vf.iconAbsPath;

    {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        if (st.activeContexts.find(instanceKey) != st.activeContexts.end()) {
            return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: module is already initialized");
        }
        st.activeContexts.emplace(instanceKey, ctx.get());
        appLibDir = st.appLibDir;
        engineSetup = st.engineSetup;
        engineSetupUser = st.engineSetupUser;
        onMount = st.onMount;
        surfaceUser = st.surfaceUser;
        formBSink = st.formBSink;
        hostServicesFactory = st.hostServicesFactory;
        routeSessionFactory = st.routeSessionFactory;
    }

    auto releaseActive = [&]() {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        st.activeContexts.erase(instanceKey);
    };

    // Create the `S1` `logos::sdk::RouteSet` route session when paired with a backend [B2-C1].
    if (bf.present) {
        if (routeSessionFactory) {
            ctx->routeSession = routeSessionFactory(modName, input->runtime_control);
        } else if (input->runtime_control != nullptr) {
            ctx->routeSession = std::make_shared<view::RuntimeRouteSession>(input->runtime_control);
        }
    }

    std::string guiErr;
    const bool ran = runOnGuiThreadSync([&]() {
        view::registerLogosView();

        auto engine = std::make_unique<QQmlEngine>();
        lcn::qt::sandbox::configure(engine.get(), qFolder, qEntry, QString::fromStdString(appLibDir), qMod);

        const QStringList refusedMods = lcn::qt::sandbox::refusedModulesInProcess(engine.get());
        if (!refusedMods.isEmpty()) {
            guiErr = "refused Qt QML modules already loaded in process: "
                + refusedMods.join(QStringLiteral(", ")).toStdString();
            return;
        }

        bool notifiedFormBSink = false;
        std::unique_ptr<view::HostServices> hostServices;
        if (formBSink != nullptr) {
            hostServices = formBSink->onEngineCreated(ctx->key, ctx->ownerSlot, engine.get());
            notifiedFormBSink = true;
        }
        if (!hostServices && hostServicesFactory) {
            hostServices = hostServicesFactory(ctx->moduleName, engine.get());
        }
        if (!hostServices) {
            hostServices = std::make_unique<view::DefaultHostServices>(engine.get());
        }
        auto viewContext
            = std::make_unique<view::ViewContext>(engine.get(), surface, ctx->routeSession, hostServices.get());

        if (engineSetup != nullptr) {
            engineSetup(engineSetupUser, ctx->moduleName.c_str(), engine.get());
        }

        auto failGui = [&](std::string err) {
            guiErr = std::move(err);
            viewContext->beginShutdown();
            viewContext.reset();
            hostServices.reset();
            if (notifiedFormBSink && formBSink != nullptr) {
                formBSink->onEngineCreateFailed(ctx->key);
            }
            engine.reset();
        };

        auto comp = std::make_unique<QQmlComponent>(
            engine.get(), QUrl::fromLocalFile(qEntry), QQmlComponent::PreferSynchronous);
        if (comp->isError() || !comp->isReady()) {
            const std::string err = "QML component failed: " + comp->errorString().toStdString();
            comp.reset();
            failGui(err);
            return;
        }

        std::unique_ptr<QObject> rawRoot(comp->create());
        if (!rawRoot) {
            const std::string err = "QML root creation failed: " + comp->errorString().toStdString();
            comp.reset();
            failGui(err);
            return;
        }

        auto* item = qobject_cast<QQuickItem*>(rawRoot.get());
        if (item == nullptr) {
            rawRoot.reset();
            comp.reset();
            failGui("QML root object must be a QQuickItem");
            return;
        }
        lcn::qt::sandbox::refuseDrops(item);

        ctx->viewContextRef = viewContext.get();
        if (formBSink != nullptr) {
            FormBViewMountPayload payload;
            payload.key = ctx->key;
            payload.ownerSlot = ctx->ownerSlot;
            payload.resourceFolder = ctx->resourceFolder;
            payload.entryPath = ctx->entryPath;
            payload.title = ctx->title;
            payload.iconPath = ctx->iconPath;
            payload.engine = std::move(engine);
            payload.hostServices = std::move(hostServices);
            payload.viewContext = std::move(viewContext);
            payload.component = std::move(comp);
            payload.root = rawRoot.release();
            if (!formBSink->onViewCreated(std::move(payload))) {
                guiErr = "Form B surface registry refused view mount";
                return;
            }
            ctx->ownedByFormBSink = true;
            ctx->mounted = true;
            return;
        }

        ctx->engine = std::move(engine);
        ctx->hostServices = std::move(hostServices);
        ctx->viewContext = std::move(viewContext);
        ctx->component = std::move(comp);
        ctx->root = rawRoot.release();

        if (onMount != nullptr) {
            const lcn_view_surface_info_t info = fillSurfaceInfo(*ctx);
            onMount(surfaceUser, &info);
            ctx->mounted = true;
        }
    });

    if (!ran) {
        if (ctx->routeSession) ctx->routeSession->close();
        releaseActive();
        return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: Qt application is not running");
    }
    if (!guiErr.empty()) {
        if (ctx->routeSession) ctx->routeSession->close();
        runOnGuiThreadSync([&]() {
            if (ctx->viewContext) ctx->viewContext->beginShutdown();
            if (ctx->engine) ctx->engine->setInterrupted(true);
            if (ctx->root) {
                delete ctx->root.data();
                ctx->root.clear();
            }
            ctx->component.reset();
            ctx->viewContext.reset();
            ctx->hostServices.reset();
            ctx->engine.reset();
        });
        releaseActive();
        return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: " + guiErr);
    }

    // Start asynchronous backend route establishment OFF the GUI thread [B2-C1, PRESENTATION-PROFILE.md §6].
    if (bf.present && ctx->routeSession && ctx->viewContextRef) {
        QPointer<view::ViewContext> vcGuard(ctx->viewContextRef);
        view::QtMainExecutor* exec = ctx->viewContextRef->executor();
        auto gen = ctx->viewContextRef->generationToken();
        const std::uint64_t at = gen->load(std::memory_order_acquire);

        ctx->routeSession->setSessionEndedCallback(
            [vcGuard, exec, gen, at](std::string_view code, std::string_view msg) {
                std::string codeCopy(code);
                std::string msgCopy(msg);
                exec->post(::logos::sdk::Closure([vcGuard, gen, at, c = std::move(codeCopy), m = std::move(msgCopy)]() {
                    if (!vcGuard || gen->load(std::memory_order_acquire) != at) return;
                    vcGuard->backendStopped(QString::fromStdString(c), QString::fromStdString(m));
                }));
            });

        ctx->routeSession->openAsync(backendContractRoot, std::move(backendSchemaCbor),
            [vcGuard, exec, gen, at](bool ok, std::string code, std::string msg) {
                exec->post(::logos::sdk::Closure([vcGuard, gen, at, ok, c = std::move(code), m = std::move(msg)]() {
                    if (!vcGuard || gen->load(std::memory_order_acquire) != at) return;
                    if (ok) {
                        vcGuard->start();
                    } else {
                        vcGuard->backendStopped(QString::fromStdString(c), QString::fromStdString(m));
                    }
                }));
            });
    }

    *outContext = reinterpret_cast<logos_module_context_t*>(ctx.release());
    return makeOk();
}

void qmlAdapterDestroyImpl(logos_module_context_t* context, const char* /*module*/)
{
    if (context == nullptr) return;
    std::unique_ptr<AdapterViewContext> ctx(reinterpret_cast<AdapterViewContext*>(context));
    const ViewInstanceKey key = ctx->key;

    lcn_view_withdraw_fn onWithdraw = nullptr;
    void* surfaceUser = nullptr;
    IFormBSurfaceSink* formBSink = nullptr;
    {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        auto it = st.activeContexts.find(key);
        if (it != st.activeContexts.end() && it->second == ctx.get()) {
            st.activeContexts.erase(it);
        }
        onWithdraw = st.onWithdraw;
        surfaceUser = st.surfaceUser;
        formBSink = st.formBSink;
    }

  // [PRESENTATION-PROFILE.md §6, Q2-C5, G1109, B2-C1]:
  // 1. On GUI thread: bump generation, cancel all pending `ViewCall`s & file transfers, close
  //    picked files & abort uncommitted saves, stop `ViewBackend` subscriptions, close executor.
  // 2. Cut `S1` `RouteSet` (`routeSession->close()`) STRICTLY BEFORE `engine->setInterrupted(true)`
  //    and `onWithdraw` (`G1109`).
  // 3. On GUI thread: interrupt QML engine, invoke synchronous withdraw, then destroy (or defer per
  //    G1109 in Form B) widget, root, `QQmlComponent`, `ViewContext`, `HostServices`, `QQmlEngine`.
    runOnGuiThreadSync([&]() {
        if (ctx->ownedByFormBSink && formBSink != nullptr) {
            formBSink->onBeginShutdown(key);
        } else if (ctx->viewContext) {
            ctx->viewContext->beginShutdown();
        }
    });

    if (ctx->routeSession) {
        ctx->routeSession->close();
    }

    runOnGuiThreadSync([&]() {
        if (ctx->ownedByFormBSink) {
            if (formBSink != nullptr) {
                formBSink->onViewDestroy(key);
            }
            ctx->mounted = false;
            return;
        }
        if (ctx->engine) {
            ctx->engine->setInterrupted(true);
        }
        if (ctx->mounted && onWithdraw != nullptr) {
            const lcn_view_surface_info_t info = fillSurfaceInfo(*ctx);
            onWithdraw(surfaceUser, &info);
            ctx->mounted = false;
        }
        if (ctx->root) {
            if (auto* item = qobject_cast<QQuickItem*>(ctx->root.data())) {
                item->setParentItem(nullptr);
            }
            ctx->root->setParent(nullptr);
            delete ctx->root.data();
            ctx->root.clear();
        }
        ctx->component.reset();
        ctx->viewContext.reset();
        ctx->hostServices.reset();
        ctx->engine.reset();
    });
}

}  // namespace lcn::qt_host
