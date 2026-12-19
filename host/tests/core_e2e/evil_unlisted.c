/* evil_unlisted.c: unlisted native module with load-time constructor for live C3 E2E and NC-Q4-1.
 * Must NEVER be mapped into `lcn-qt-host --group`: `before_load` refuses it before `dlopen`, so
 * `evil_ctor` never executes and `LCN_E2E_EVIL_CTOR` is never created! */
#include <logos_types.h>

#include <stdio.h>
#include <stdlib.h>

__attribute__((constructor)) static void evil_ctor(void) {
  const char *p = getenv("LCN_E2E_EVIL_CTOR");
  if (p != NULL && p[0] != '\0') {
    FILE *f = fopen(p, "wb");
    if (f != NULL) {
      fputs("CTOR_RAN\n", f);
      fclose(f);
    }
  }
}

#if defined(_WIN32)
#define LCN_E2E_EXPORT __declspec(dllexport)
#else
#define LCN_E2E_EXPORT __attribute__((visibility("default")))
#endif

LCN_E2E_EXPORT const char *logos_evil_unlisted_MODULE_name(void) { return "evil_unlisted"; }

LCN_E2E_EXPORT logos_result_t logos_evil_unlisted_MODULE_init(const logos_module_init_input_t *input,
                                                              logos_module_context_t **out_context) {
  (void)input;
  if (out_context != NULL) *out_context = NULL;
  logos_result_t r = {LOGOS_OK, NULL, NULL, 0};
  return r;
}

LCN_E2E_EXPORT void logos_evil_unlisted_MODULE_destroy(logos_module_context_t *context) { (void)context; }
