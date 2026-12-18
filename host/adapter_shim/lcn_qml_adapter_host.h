/* lcn_qml_adapter_host.h: internal host-binding contract for the pure-C forwarding
 * `liblcn_qml_adapter.{so,dylib}` shim [G1181, Q2-C1].
 *
 * The shim holds zero Qt and zero LcnQt::guard symbols so the host executable remains the ONE
 * image holding LcnQt::guard / LcnQt::guard_widgets static state (guard/README.md). */
#ifndef LCN_QML_ADAPTER_HOST_H
#define LCN_QML_ADAPTER_HOST_H

#include <stdint.h>

#include "lcn/qml_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LCN_QML_ADAPTER_HOST_VTABLE_VERSION 1u

typedef logos_result_t (*lcn_qml_adapter_init_fn)(const logos_module_init_input_t *input,
                                                  logos_module_context_t **out_context, const char *module);
typedef void (*lcn_qml_adapter_destroy_fn)(logos_module_context_t *context, const char *module);

typedef struct {
  uint32_t size;    /* sizeof(lcn_qml_adapter_host_vtable_t) */
  uint32_t version; /* LCN_QML_ADAPTER_HOST_VTABLE_VERSION */
  lcn_qml_adapter_init_fn init;
  lcn_qml_adapter_destroy_fn destroy;
} lcn_qml_adapter_host_vtable_t;

/* Binds the host executable's adapter implementation into the loaded shim.
 * Must be called once by the Qt host before any view stub is loaded.
 * Returns 0 on success, -1 on invalid vtable or if already bound. */
int lcn_qml_adapter_bind_host(const lcn_qml_adapter_host_vtable_t *vtable);

/* Unbinds the host implementation (used during host shutdown or tests). */
void lcn_qml_adapter_unbind_host(void);

#ifdef __cplusplus
}
#endif

#endif
