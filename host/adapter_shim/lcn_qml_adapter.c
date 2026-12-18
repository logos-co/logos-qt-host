/* lcn_qml_adapter.c: zero-Qt, zero-LcnQt::guard pure-C forwarding dylib [G1181, Q2-C1].
 *
 * View stubs (docs/STUB-FORMAT.md) import `lcn_qml_adapter_init` and `lcn_qml_adapter_destroy`
 * from `liblcn_qml_adapter.{so,dylib}`. The host executable loads this shim from its private
 * `libexec/lcn-qt-host/` folder via full-path `dlopen` and binds its own single-image C++ QML
 * adapter via `lcn_qml_adapter_bind_host`. If ever invoked unbound, this shim fails closed. */
#include <stdatomic.h>
#include <stddef.h>

#include "lcn_qml_adapter_host.h"

#if defined(_WIN32)
#define LCN_ADAPTER_EXPORT __declspec(dllexport)
#else
#define LCN_ADAPTER_EXPORT __attribute__((visibility("default")))
#endif

static _Atomic(const lcn_qml_adapter_host_vtable_t *) g_host_vtable = NULL;

LCN_ADAPTER_EXPORT int lcn_qml_adapter_bind_host(const lcn_qml_adapter_host_vtable_t *vtable) {
  if (vtable == NULL || vtable->size != sizeof(*vtable) ||
      vtable->version != LCN_QML_ADAPTER_HOST_VTABLE_VERSION || vtable->init == NULL ||
      vtable->destroy == NULL) {
    return -1;
  }
  const lcn_qml_adapter_host_vtable_t *expected = NULL;
  if (!atomic_compare_exchange_strong_explicit(&g_host_vtable, &expected, vtable, memory_order_release,
                                               memory_order_acquire)) {
    return -1;
  }
  return 0;
}

LCN_ADAPTER_EXPORT void lcn_qml_adapter_unbind_host(void) {
  atomic_store_explicit(&g_host_vtable, NULL, memory_order_release);
}

LCN_ADAPTER_EXPORT logos_result_t lcn_qml_adapter_init(const logos_module_init_input_t *input,
                                                       logos_module_context_t **out_context,
                                                       const char *module) {
  const lcn_qml_adapter_host_vtable_t *vt = atomic_load_explicit(&g_host_vtable, memory_order_acquire);
  if (vt == NULL || vt->init == NULL) {
    if (out_context != NULL) {
      *out_context = NULL;
    }
    logos_result_t r;
    r.code = LOGOS_ERR_MODULE;
    r.message = "lcn_qml_adapter: host is not bound";
    r.detail = NULL;
    r.detail_len = 0;
    return r;
  }
  return vt->init(input, out_context, module);
}

LCN_ADAPTER_EXPORT void lcn_qml_adapter_destroy(logos_module_context_t *context, const char *module) {
  const lcn_qml_adapter_host_vtable_t *vt = atomic_load_explicit(&g_host_vtable, memory_order_acquire);
  if (vt == NULL || vt->destroy == NULL) {
    return;
  }
  vt->destroy(context, module);
}
