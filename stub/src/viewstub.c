/* lcn_vs_*: the emitter's entry points [G1143, G1144]. */
#include <stdio.h>
#include <string.h>

#include "blake3.h"
#include "emit.h"

void vs_blake3(const uint8_t *data, size_t n, uint8_t out[32]) {
  blake3_hasher h;
  blake3_hasher_init(&h);
  blake3_hasher_update(&h, data, n);
  blake3_hasher_finalize(&h, out, 32);
}

static const struct {
  lcn_vs_platform p;
  const char *name;
} PLATFORMS[] = {
    {LCN_VS_DARWIN_ARM64, "darwin-arm64"},
    {LCN_VS_LINUX_X86_64, "linux-x86_64"},
    {LCN_VS_LINUX_AARCH64, "linux-aarch64"},
    {LCN_VS_WINDOWS_X86_64, "windows-x86_64"},
};

const char *lcn_vs_platform_name(lcn_vs_platform platform) {
  for (size_t i = 0; i < sizeof PLATFORMS / sizeof PLATFORMS[0]; i++)
    if (PLATFORMS[i].p == platform) return PLATFORMS[i].name;
  return NULL;
}

lcn_vs_platform lcn_vs_platform_from_name(const char *name) {
  if (name == NULL) return LCN_VS_NO_PLATFORM;
  for (size_t i = 0; i < sizeof PLATFORMS / sizeof PLATFORMS[0]; i++)
    if (strcmp(PLATFORMS[i].name, name) == 0) return PLATFORMS[i].p;
  return LCN_VS_NO_PLATFORM;
}

lcn_vs_platform lcn_vs_host_platform(void) {
#if defined(__APPLE__) && defined(__aarch64__)
  return LCN_VS_DARWIN_ARM64;
#elif defined(__linux__) && defined(__x86_64__)
  return LCN_VS_LINUX_X86_64;
#elif defined(__linux__) && defined(__aarch64__)
  return LCN_VS_LINUX_AARCH64;
#elif defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
  return LCN_VS_WINDOWS_X86_64;
#else
  return LCN_VS_NO_PLATFORM;
#endif
}

static void set_err(char *err, size_t errlen, const char *msg) {
  if (err != NULL && errlen > 0) snprintf(err, errlen, "%s", msg);
}

/* The stub in a fresh buffer, or -1 with the reason. */
static int emit_buf(const char *module, uint32_t format, lcn_vs_platform platform, vs_buf *b, char *err,
                    size_t errlen) {
  vb_init(b);
  if (format != LCN_VS_FORMAT_1) {
    if (err != NULL && errlen > 0)
      snprintf(err, errlen, "stub format %u is not one this emitter writes (it writes format 1)",
               (unsigned)format);
    return -1;
  }
  if (lcn_vs_platform_name(platform) == NULL) {
    set_err(err, errlen, "unknown stub platform");
    return -1;
  }
  if (lcn_vs_check_module_name(module, 0, err, errlen) != 0) return -1;
  char cname[160];
  if (lcn_vs_project_module(module, cname, sizeof cname) < 0) {
    set_err(err, errlen, "module name projection does not fit");
    return -1;
  }
  switch (platform) {
  case LCN_VS_DARWIN_ARM64:
    vs_emit_macho_arm64(b, module, cname);
    break;
  case LCN_VS_LINUX_X86_64:
  case LCN_VS_LINUX_AARCH64:
    vs_emit_elf(b, module, cname, platform);
    break;
  case LCN_VS_WINDOWS_X86_64:
    vs_emit_pe_x64(b, module, cname);
    break;
  case LCN_VS_NO_PLATFORM:
    break; /* refused by the caller, with the platform check above */
  }
  if (b->oom) {
    vb_free(b);
    set_err(err, errlen, "out of memory");
    return -1;
  }
  return 0;
}

int lcn_vs_emit(const char *module, uint32_t format, lcn_vs_platform platform, uint8_t *out, size_t cap,
                size_t *len, char *err, size_t errlen) {
  vs_buf b;
  if (emit_buf(module, format, platform, &b, err, errlen) != 0) return -1;
  if (len != NULL) *len = b.len;
  int rc = 0;
  if (out == NULL || b.len > cap)
    rc = 1;
  else
    memcpy(out, b.p, b.len);
  vb_free(&b);
  return rc;
}

int lcn_vs_digest(const char *module, uint32_t format, lcn_vs_platform platform, uint8_t digest[32],
                  char *err, size_t errlen) {
  vs_buf b;
  if (emit_buf(module, format, platform, &b, err, errlen) != 0) return -1;
  vs_blake3(b.p, b.len, digest);
  vb_free(&b);
  return 0;
}
