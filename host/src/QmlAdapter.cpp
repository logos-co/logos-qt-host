#include "QmlAdapter.hpp"

#include "CborMin.hpp"
#include "ViewFiles.hpp"

#include <lcn/viewstub.h>
#include <lcn/qt/QmlSandbox.h>
#include <lcn/qt/ViewDrops.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QString>
#include <QThread>
#include <QUrl>

#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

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

struct TlsErrorStore {
    std::deque<std::string> order;
    std::unordered_map<std::string, std::string> messages;

    const char* store(const std::string& module, std::string msg)
    {
        if (msg.size() > LOGOS_ERROR_MESSAGE_MAX_LEN) {
            msg.resize(LOGOS_ERROR_MESSAGE_MAX_LEN);
        }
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

struct AdapterGlobalState {
    std::mutex mu;
    std::string appLibDir;
    lcn_engine_setup_fn engineSetup = nullptr;
    void* engineSetupUser = nullptr;
    lcn_view_mount_fn onMount = nullptr;
    lcn_view_withdraw_fn onWithdraw = nullptr;
    void* surfaceUser = nullptr;
    std::unordered_set<std::string> activeModules;
};

AdapterGlobalState& globalState()
{
    static AdapterGlobalState s;
    return s;
}

struct ViewContext {
    std::string moduleName;
    std::string resourceFolder;
    std::string entryPath;
    std::string title;
    std::optional<std::string> iconPath;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QQmlComponent> component;
    std::unique_ptr<QObject> root;
    bool mounted = false;
};

lcn_view_surface_info_t fillSurfaceInfo(const ViewContext& ctx)
{
    lcn_view_surface_info_t info{};
    info.size = sizeof(lcn_view_surface_info_t);
    info.module_name = ctx.moduleName.c_str();
    info.resource_folder = ctx.resourceFolder.c_str();
    info.entry_path = ctx.entryPath.c_str();
    info.title = ctx.title.c_str();
    info.icon_path = ctx.iconPath.has_value() ? ctx.iconPath->c_str() : nullptr;
    info.qml_engine = ctx.engine.get();
    info.root_object = ctx.root.get();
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

void resetQmlAdapterHostForTesting()
{
    auto& st = globalState();
    std::lock_guard<std::mutex> lock(st.mu);
    st.engineSetup = nullptr;
    st.engineSetupUser = nullptr;
    st.onMount = nullptr;
    st.onWithdraw = nullptr;
    st.surfaceUser = nullptr;
    st.activeModules.clear();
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
        return makeModuleError(modName, LOGOS_ERR_INVALID_PARAMS, "lcn_qml_adapter: null init input or out_context");
    }
    if (input->struct_size < sizeof(logos_module_init_input_t)) {
        return makeModuleError(modName, LOGOS_ERR_INVALID_PARAMS, "lcn_qml_adapter: init input struct_size too small");
    }
    if (input->configuration_cbor == nullptr || input->configuration_cbor_len == 0u) {
        return makeModuleError(
            modName, LOGOS_ERR_INVALID_PARAMS, "lcn_qml_adapter: missing qt_view.config configuration_cbor");
    }

  // Decode strict deterministic CBOR `logos.module_configuration.configuration_input`
  // [SPEC CONFIG §6 l.227] containing `qt_view.config` [Q2-C2].
    const auto cfgRes = decodeViewConfigInput(input->configuration_cbor, input->configuration_cbor_len);
    if (!cfgRes.value.has_value()) {
        return makeModuleError(
            modName, LOGOS_ERR_INVALID_PARAMS, "lcn_qml_adapter: invalid configuration_input: " + cfgRes.error);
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

  // Reserve module name (reject duplicate active init [Q2-C6]) and snapshot host config/hooks.
    std::string appLibDir;
    lcn_engine_setup_fn engineSetup = nullptr;
    void* engineSetupUser = nullptr;
    lcn_view_mount_fn onMount = nullptr;
    void* surfaceUser = nullptr;
    {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        if (st.activeModules.find(modName) != st.activeModules.end()) {
            return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: module is already initialized");
        }
        st.activeModules.insert(modName);
        appLibDir = st.appLibDir;
        engineSetup = st.engineSetup;
        engineSetupUser = st.engineSetupUser;
        onMount = st.onMount;
        surfaceUser = st.surfaceUser;
    }

    auto releaseActive = [&]() {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        st.activeModules.erase(modName);
    };

    auto ctx = std::make_unique<ViewContext>();
    ctx->moduleName = modName;
    ctx->resourceFolder = vf.canonicalResourceFolder;
    ctx->entryPath = vf.entryAbsPath;
    ctx->title = vf.metadata.title;
    ctx->iconPath = vf.iconAbsPath;

    std::string guiErr;
    const bool ran = runOnGuiThreadSync([&]() {
        auto engine = std::make_unique<QQmlEngine>();
        lcn::qt::sandbox::configure(engine.get(), qFolder, qEntry, QString::fromStdString(appLibDir), qMod);

        const QStringList refusedMods = lcn::qt::sandbox::refusedModulesInProcess(engine.get());
        if (!refusedMods.isEmpty()) {
            guiErr = "refused Qt QML modules already loaded in process: "
                + refusedMods.join(QStringLiteral(", ")).toStdString();
            return;
        }

        if (engineSetup != nullptr) {
            engineSetup(engineSetupUser, ctx->moduleName.c_str(), engine.get());
        }

        auto comp = std::make_unique<QQmlComponent>(
            engine.get(), QUrl::fromLocalFile(qEntry), QQmlComponent::PreferSynchronous);
        if (comp->isError() || !comp->isReady()) {
            guiErr = "QML component failed: " + comp->errorString().toStdString();
            return;
        }

        std::unique_ptr<QObject> root(comp->create());
        if (!root) {
            guiErr = "QML root creation failed: " + comp->errorString().toStdString();
            return;
        }

        if (auto* item = qobject_cast<QQuickItem*>(root.get())) {
            lcn::qt::sandbox::refuseDrops(item);
        }

        ctx->engine = std::move(engine);
        ctx->component = std::move(comp);
        ctx->root = std::move(root);

        if (onMount != nullptr) {
            const lcn_view_surface_info_t info = fillSurfaceInfo(*ctx);
            onMount(surfaceUser, &info);
            ctx->mounted = true;
        }
    });

    if (!ran) {
        releaseActive();
        return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: Qt application is not running");
    }
    if (!guiErr.empty()) {
    // Ensure any partial Qt objects are destroyed on the GUI thread before freeing ctx.
        runOnGuiThreadSync([&]() {
            if (ctx->engine) ctx->engine->setInterrupted(true);
            ctx->root.reset();
            ctx->component.reset();
            ctx->engine.reset();
        });
        releaseActive();
        return makeModuleError(modName, LOGOS_ERR_MODULE, "lcn_qml_adapter: " + guiErr);
    }

    *outContext = reinterpret_cast<logos_module_context_t*>(ctx.release());
    return makeOk();
}

void qmlAdapterDestroyImpl(logos_module_context_t* context, const char* /*module*/)
{
    if (context == nullptr) return;
    std::unique_ptr<ViewContext> ctx(reinterpret_cast<ViewContext*>(context));
    const std::string modName = ctx->moduleName;

    lcn_view_withdraw_fn onWithdraw = nullptr;
    void* surfaceUser = nullptr;
    {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        onWithdraw = st.onWithdraw;
        surfaceUser = st.surfaceUser;
    }

  // PRESENTATION-PROFILE.md §6 + Q2-C5:
  // 1. Interrupt QML engine FIRST so no further JS runs.
  // 2. Invoke host withdraw hook synchronously on GUI thread.
  // 3. Unparent and destroy root object & QQmlComponent BEFORE destroying QQmlEngine.
    runOnGuiThreadSync([&]() {
        if (ctx->engine) {
            ctx->engine->setInterrupted(true);
        }
        if (ctx->mounted && onWithdraw != nullptr) {
            const lcn_view_surface_info_t info = fillSurfaceInfo(*ctx);
            onWithdraw(surfaceUser, &info);
            ctx->mounted = false;
        }
        if (ctx->root) {
            if (auto* item = qobject_cast<QQuickItem*>(ctx->root.get())) {
                item->setParentItem(nullptr);
            }
            ctx->root->setParent(nullptr);
            ctx->root.reset();
        }
        ctx->component.reset();
        ctx->engine.reset();
    });

    {
        auto& st = globalState();
        std::lock_guard<std::mutex> lock(st.mu);
        st.activeModules.erase(modName);
    }
}

}  // namespace lcn::qt_host
