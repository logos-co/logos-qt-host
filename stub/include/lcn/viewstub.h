/* lcn/viewstub.h: the view-stub emitter [G1143, G1144].
 *
 * A view's native artifact is a stub generated from its module name: three exports,
 * logos_<C>_MODULE_name, _MODULE_init and _MODULE_destroy, the last two forwarding to the
 * QML adapter of the Qt host with the module name as the last argument (include/lcn/qml_adapter.h).
 * The bytes depend only on the module name, the format and the platform, so the Qt host, the view
 * kit and Basecamp's installer all compute the same digest. docs/STUB-FORMAT.md describes format 1.
 *
 * Every function here is reentrant and keeps no state. */
#ifndef LCN_VIEWSTUB_H
#define LCN_VIEWSTUB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The one stub format this emitter writes. Another layout is another format. */
#define LCN_VS_FORMAT_1 1u

/* The largest stub of format 1, on any platform, in bytes (an upper bound, for callers' buffers). */
#define LCN_VS_MAX_SIZE 65536u

/* The platforms of format 1. The values are stable: 5 is kept for darwin-x86_64 if it is ever added. */
typedef enum {
  LCN_VS_NO_PLATFORM = 0, /* "none": what lcn_vs_host_platform and lcn_vs_platform_from_name return */
  LCN_VS_DARWIN_ARM64 = 1,
  LCN_VS_LINUX_X86_64 = 2,
  LCN_VS_LINUX_AARCH64 = 3,
  LCN_VS_WINDOWS_X86_64 = 4
} lcn_vs_platform;

/* Writes the stub of `module` for `format` and `platform` into `out` (at most `cap` bytes) and its
 * size into `*len`, also when `cap` is too small (then it returns 1 and writes nothing). 0 on
 * success; -1 on a refusal (an invalid module name, an unknown format or platform, no memory), with
 * the reason in `err` (NUL-terminated, at most `errlen` bytes; may be NULL). */
int lcn_vs_emit(const char *module, uint32_t format, lcn_vs_platform platform, uint8_t *out, size_t cap,
                size_t *len, char *err, size_t errlen);

/* BLAKE3-256 of the stub: what an accepted artifact digest of that view must be. 0 or -1 as above. */
int lcn_vs_digest(const char *module, uint32_t format, lcn_vs_platform platform, uint8_t digest[32],
                  char *err, size_t errlen);

/* The platform this library was built for, or 0 when format 1 has none for it. */
lcn_vs_platform lcn_vs_host_platform(void);

/* "darwin-arm64", "linux-x86_64", "linux-aarch64", "windows-x86_64"; NULL for an unknown value. */
const char *lcn_vs_platform_name(lcn_vs_platform platform);

/* The platform with that name, or 0. */
lcn_vs_platform lcn_vs_platform_from_name(const char *name);

/* RUNTIME l.284-285 and INTERFACE l.252: 0 when `name` is a runtime module name a view may have
 * (`[a-z][a-z0-9_]*`, at most 64 bytes, no `_call_` or `_publish_`, and not `logos_...` unless
 * `system` is non-zero); -1 with the reason otherwise. */
int lcn_vs_check_module_name(const char *name, int system, char *err, size_t errlen);

/* INTERFACE l.666-670: the `<module-C>` projection of a valid module name into `out` (at most
 * `cap` bytes with the NUL). Returns the projection's length, or -1 when it does not fit. */
int lcn_vs_project_module(const char *name, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
