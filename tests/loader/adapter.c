/* A test adapter with format 1's two entry points (include/lcn/qml_adapter.h). It records what each
 * call received, returns sentinels, and lets the test host read them (lcn_test_adapter_seen). */
#include <string.h>

#include "lcn/qml_adapter.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

/* What the test host compares with. */
#define SENTINEL_CONTEXT ((logos_module_context_t *)(uintptr_t)0x5a5a0001u)
static const char SENTINEL_MESSAGE[] = "adapter-message";
static const uint8_t SENTINEL_DETAIL[] = {0xd1, 0xd2, 0xd3};

typedef struct {
  unsigned init_calls, destroy_calls;
  const void *input;
  const void *out_context;
  const void *context;
  const char *init_module;
  const char *destroy_module;
} lcn_test_seen;

static lcn_test_seen seen;

EXPORT logos_result_t lcn_qml_adapter_init(const logos_module_init_input_t *input,
                                           logos_module_context_t **out_context, const char *module) {
  seen.init_calls++;
  seen.input = input;
  seen.out_context = out_context;
  seen.init_module = module;
  *out_context = SENTINEL_CONTEXT;
  logos_result_t r;
  memset(&r, 0, sizeof r);
  r.code = (logos_error_code_t)7;
  r.message = SENTINEL_MESSAGE;
  r.detail = SENTINEL_DETAIL;
  r.detail_len = sizeof SENTINEL_DETAIL;
  return r;
}

EXPORT void lcn_qml_adapter_destroy(logos_module_context_t *context, const char *module) {
  seen.destroy_calls++;
  seen.context = context;
  seen.destroy_module = module;
}

/* For the test host: a copy of what the adapter has seen, and the sentinels it returns. */
EXPORT void lcn_test_adapter_seen(lcn_test_seen *out, const void **sentinel_context,
                                  const char **sentinel_message, const uint8_t **sentinel_detail,
                                  size_t *sentinel_detail_len) {
  *out = seen;
  *sentinel_context = SENTINEL_CONTEXT;
  *sentinel_message = SENTINEL_MESSAGE;
  *sentinel_detail = SENTINEL_DETAIL;
  *sentinel_detail_len = sizeof SENTINEL_DETAIL;
}
