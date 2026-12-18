#pragma once
// QmlAdapter.hpp: single-image C++ QML adapter bound into `liblcn_qml_adapter` [G1181, Q2-C1].
//
// Runs inside the host executable image so all LcnQt::guard calls (`refuseViewFolders`,
// `configure`, `refusedModulesInProcess`, `ViewLog`, `WindowGuard`, `DropRefuser`) share the
// process's ONE static copy of LcnQt::guard (guard/README.md).

#include "lcn/qml_adapter.h"
#include "lcn/trusted_qt_host.h"
#include "lcn_qml_adapter_host.h"
#include "view/RouteSession.hpp"
#include "view/ViewHost.hpp"

#include <QPointer>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class QObject;
class QQmlComponent;
class QQmlEngine;

namespace lcn::qt_host {

namespace view {
class ViewContext;
}

struct ViewInstanceKey {
    std::uint64_t memberSeq = 0;  // 0 in solo/test mode; >= 1 in `--group` mode
    std::string moduleName;
    std::string instanceId;

    bool operator==(const ViewInstanceKey& other) const = default;
};

struct ViewInstanceKeyHash {
    std::size_t operator()(const ViewInstanceKey& k) const noexcept
    {
        const std::size_t h1 = std::hash<std::uint64_t>{}(k.memberSeq);
        const std::size_t h2 = std::hash<std::string>{}(k.moduleName);
        const std::size_t h3 = std::hash<std::string>{}(k.instanceId);
        return h1 ^ (h2 << 1u) ^ (h3 << 2u);
    }
};

struct FormBViewMountPayload {
    ViewInstanceKey key;
    void* ownerSlot = nullptr;
    std::string resourceFolder;
    std::string entryPath;
    std::string title;
    std::optional<std::string> iconPath;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<view::HostServices> hostServices;
    std::unique_ptr<view::ViewContext> viewContext;
    std::unique_ptr<QQmlComponent> component;
    QPointer<QObject> root;
};

// Widgets-free delegation interface implemented ONLY by `FormBSurfaceRegistry` inside `lcn-qt-host`
// (`LCN_QT_HOST_WITH_WIDGETS == 1`), keeping `QmlAdapter.cpp` 100% Widgets-free for
// `lcn-qt-view-host` [G1223].
class IFormBSurfaceSink {
public:
    virtual ~IFormBSurfaceSink() = default;
    virtual std::unique_ptr<view::HostServices> onEngineCreated(
        const ViewInstanceKey& key, void* ownerSlot, QQmlEngine* engine)
        = 0;
    virtual void onEngineCreateFailed(const ViewInstanceKey& key) = 0;
    virtual bool onViewCreated(FormBViewMountPayload payload) = 0;
    virtual void onBeginShutdown(const ViewInstanceKey& key) = 0;
    virtual void onViewDestroy(const ViewInstanceKey& key) = 0;
};

struct AdapterHostConfig {
  // Application library directory passed to `lcn::qt::sandbox::configure` (e.g. `<bin>/../lib`).
    std::string appLibDir;
};

using HostServicesFactory
    = std::function<std::unique_ptr<view::HostServices>(const std::string& moduleName, QQmlEngine* engine)>;
using RouteSessionFactory = std::function<std::shared_ptr<view::IRouteSession>(
    const std::string& moduleName, const logos_runtime_control_binding_t* rc)>;

// Initializes the single-image adapter with host configuration and returns the vtable to pass to
// `lcn_qml_adapter_bind_host`.
const lcn_qml_adapter_host_vtable_t* initQmlAdapterHost(const AdapterHostConfig& cfg);

// Registers optional engine setup callback (invoked on GUI thread after `configure()`).
int registerAdapterEngineSetup(lcn_engine_setup_fn fn, void* user);

// Registers optional mount/withdraw surface callbacks (invoked synchronously on GUI thread).
int registerAdapterSurfaceHooks(lcn_view_mount_fn onMount, lcn_view_withdraw_fn onWithdraw, void* user);

// Registers the Form B surface sink (`FormBSurfaceRegistry` in `lcn-qt-host`). Passing nullptr
// unregisters. Returns 0 on success, -1 if already registered.
int registerAdapterFormBSurfaceSink(IFormBSurfaceSink* sink);

// Registers a factory creating per-view `Logos.View 1.0` `HostServices` (wired to Form A
// `FormAViewHost` on Linux, and hookable by Q4's Form B registry) [B2-C1]. Pass empty function
// to unregister. Returns 0 on success, -1 if already registered.
int registerAdapterHostServicesFactory(HostServicesFactory fn);

// Test seam: overrides `RuntimeRouteSession` creation for unit tests (pass empty to restore).
void setAdapterRouteSessionFactoryForTesting(RouteSessionFactory fn);

// Fail-closed gate verifying `installCombinedShortcutMatcher()` succeeded before any view loads
// [PRESENTATION-PROFILE.md §7.6 rule 4, G1225, Q4-C6].
void setQmlAdapterShortcutMatcherReady(bool ready);
bool isQmlAdapterShortcutMatcherReady();

// Marks whether the host Qt application event loop is able to service cross-thread calls [Q2-R2].
// Set to false only after `runHostMain` has finished draining `lcn_member_run`.
void setQmlAdapterHostAlive(bool alive);

// Called on the Qt GUI thread from `on_member_remove` to clean up any abandoned `AdapterViewContext`
// left behind when per-member carrier loss skipped `_MODULE_destroy` [Q4-C3].
void qmlAdapterOnMemberRemoved(std::uint64_t memberSeq);

// Resets adapter hooks and active-module table (for unit tests only).
void resetQmlAdapterHostForTesting();

// UTF-8 codepoint-boundary truncation helper exposed for unit testing [Q2-R3].
std::string clipUtf8ErrorForTesting(std::string msg, std::size_t maxBytes);

// Direct entry points exposed for unit tests and host vtable binding.
logos_result_t qmlAdapterInitImpl(
    const logos_module_init_input_t* input, logos_module_context_t** outContext, const char* module);
void qmlAdapterDestroyImpl(logos_module_context_t* context, const char* module);

}  // namespace lcn::qt_host
