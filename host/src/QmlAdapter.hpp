#pragma once
// QmlAdapter.hpp: single-image C++ QML adapter bound into `liblcn_qml_adapter` [G1181, Q2-C1].
//
// Runs inside the host executable image so all LcnQt::guard calls (`refuseViewFolders`,
// `configure`, `refusedModulesInProcess`, `ViewLog`, `WindowGuard`, `DropRefuser`) share the
// process's ONE static copy of LcnQt::guard (guard/README.md).

#include "lcn/qml_adapter.h"
#include "lcn/trusted_qt_host.h"
#include "lcn_qml_adapter_host.h"

#include <string>

namespace lcn::qt_host {

struct AdapterHostConfig {
  // Application library directory passed to `lcn::qt::sandbox::configure` (e.g. `<bin>/../lib`).
    std::string appLibDir;
};

// Initializes the single-image adapter with host configuration and returns the vtable to pass to
// `lcn_qml_adapter_bind_host`.
const lcn_qml_adapter_host_vtable_t* initQmlAdapterHost(const AdapterHostConfig& cfg);

// Registers optional engine setup callback (invoked on GUI thread after `configure()`).
int registerAdapterEngineSetup(lcn_engine_setup_fn fn, void* user);

// Registers optional mount/withdraw surface callbacks (invoked synchronously on GUI thread).
int registerAdapterSurfaceHooks(lcn_view_mount_fn onMount, lcn_view_withdraw_fn onWithdraw, void* user);

// Resets adapter hooks and active-module table (for unit tests only).
void resetQmlAdapterHostForTesting();

// Direct entry points exposed for unit tests and host vtable binding.
logos_result_t qmlAdapterInitImpl(
    const logos_module_init_input_t* input, logos_module_context_t** outContext, const char* module);
void qmlAdapterDestroyImpl(logos_module_context_t* context, const char* module);

}  // namespace lcn::qt_host
