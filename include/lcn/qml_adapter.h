/* lcn/qml_adapter.h: the QML adapter's two entry points, part of view-stub format 1 [G1146].
 *
 * A view's stub (lcn/viewstub.h) forwards `logos_<C>_MODULE_init` and `_MODULE_destroy` to these,
 * with the module's name added as the last argument. They stay, with these exact signatures, for as
 * long as any host accepts format 1 (docs/STUB-FORMAT.md §1).
 *
 * The adapter is a library of the Qt host program: `liblcn_qml_adapter.dylib` (install name
 * `@rpath/liblcn_qml_adapter.dylib`), `liblcn_qml_adapter.so`, or `lcn_qml_adapter.dll`. The host
 * loads it before any stub. No other program may be able to find it: not on its library path, not
 * on PATH, not beside a plain Module Host.
 *
 * What an adapter must do (design note §3.3): copy `module` rather than keep the pointer; create one
 * context per init (inits for different modules may run at the same time); keep each `message` of
 * a returned logos_result_t valid until the next call into the same module (INTERFACE l.1786), so
 * one buffer per module and thread, not per thread.
 *
 * `logos_types.h` is the canonical C mapping (logos-sdk-common's `lcn-common logos-types`). */
#ifndef LCN_QML_ADAPTER_H
#define LCN_QML_ADAPTER_H

#include "logos_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `logos_<C>_MODULE_init(input, out_context)` of the view `module` [INTERFACE l.1616-1634]. */
logos_result_t lcn_qml_adapter_init(const logos_module_init_input_t *input,
                                    logos_module_context_t **out_context, const char *module);

/* `logos_<C>_MODULE_destroy(context)` of the view `module`. */
void lcn_qml_adapter_destroy(logos_module_context_t *context, const char *module);

#ifdef __cplusplus
}
#endif

#endif
