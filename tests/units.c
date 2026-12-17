/* The emitter's units: determinism within a process, sizes, refusals, the platform table, the
 * error buffer. Across processes and machines the vectors check (nix/checks.nix) holds the bytes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emit.h"
#include "lcn/viewstub.h"

static int failures;

#define CHECK(cond, ...)                                                                                     \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      failures++;                                                                                            \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                   \
      fprintf(stderr, __VA_ARGS__);                                                                          \
      fprintf(stderr, "\n");                                                                                 \
    }                                                                                                        \
  } while (0)

static const char *const VALID[] = {
    "a",
    "z9",
    "spike_shell",
    "a__b_",
    "a_",
    "a0_1",
    "view_with_a_rather_long_name_0123456789",
    /* 64 bytes, the longest */
    "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl",
};

static const char *const INVALID[] = {
    "",
    "A",
    "1a",
    "_a",
    "a-b",
    "a.b",
    "a b",
    "aB",
    "a_call_b",
    "a_publish_b",
    "logos_x",
    "logos_",
    "a\xc3\xa9",
    /* 65 bytes */
    "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklm",
};

static void one(const char *module, lcn_vs_platform p) {
  static uint8_t a[LCN_VS_MAX_SIZE], b[LCN_VS_MAX_SIZE + 1];
  size_t la = 0, lb = 0, l0 = 0;
  char err[128];
  int rc = lcn_vs_emit(module, LCN_VS_FORMAT_1, p, NULL, 0, &l0, err, sizeof err);
  CHECK(rc == 1, "%s/%d: cap 0 gave %d (%s)", module, p, rc, err);
  CHECK(l0 > 0 && l0 <= LCN_VS_MAX_SIZE, "%s/%d: size %zu", module, p, l0);
  rc = lcn_vs_emit(module, LCN_VS_FORMAT_1, p, a, l0 - 1, &la, err, sizeof err);
  CHECK(rc == 1 && la == l0, "%s/%d: cap size-1 gave %d, %zu", module, p, rc, la);
  rc = lcn_vs_emit(module, LCN_VS_FORMAT_1, p, a, sizeof a, &la, err, sizeof err);
  CHECK(rc == 0 && la == l0, "%s/%d: emit gave %d, %zu (%s)", module, p, rc, la, err);
  memset(b, 0xa5, sizeof b);
  rc = lcn_vs_emit(module, LCN_VS_FORMAT_1, p, b, l0, &lb, NULL, 0);
  CHECK(rc == 0 && lb == la && memcmp(a, b, la) == 0, "%s/%d: a second emit differs", module, p);
  CHECK(b[l0] == 0xa5, "%s/%d: wrote past its size", module, p);
  uint8_t d1[32], d2[32];
  rc = lcn_vs_digest(module, LCN_VS_FORMAT_1, p, d1, err, sizeof err);
  vs_blake3(a, la, d2);
  CHECK(rc == 0 && memcmp(d1, d2, 32) == 0, "%s/%d: digest is not BLAKE3 of the stub", module, p);
  /* The module name is in the stub, NUL-terminated. */
  size_t n = strlen(module);
  int found = 0;
  for (size_t i = 0; i + n < la && !found; i++) found = memcmp(a + i, module, n + 1) == 0;
  CHECK(found, "%s/%d: the name is not in the stub", module, p);
}

int main(void) {
  for (int p = LCN_VS_DARWIN_ARM64; p <= LCN_VS_WINDOWS_X86_64; p++) {
    const char *pn = lcn_vs_platform_name((lcn_vs_platform)p);
    CHECK(pn != NULL && (int)lcn_vs_platform_from_name(pn) == p, "platform %d round trip", p);
    for (size_t i = 0; i < sizeof VALID / sizeof VALID[0]; i++) one(VALID[i], (lcn_vs_platform)p);
    for (size_t i = 0; i < sizeof INVALID / sizeof INVALID[0]; i++) {
      size_t len = 7;
      char err[128] = "";
      uint8_t d[32];
      int rc = lcn_vs_emit(INVALID[i], LCN_VS_FORMAT_1, (lcn_vs_platform)p, NULL, 0, &len, err, sizeof err);
      CHECK(rc == -1 && err[0] != '\0', "\"%s\"/%d: not refused (%d)", INVALID[i], p, rc);
      CHECK(lcn_vs_digest(INVALID[i], LCN_VS_FORMAT_1, (lcn_vs_platform)p, d, NULL, 0) == -1,
            "\"%s\"/%d: digest not refused", INVALID[i], p);
    }
    size_t len;
    CHECK(lcn_vs_emit(NULL, LCN_VS_FORMAT_1, (lcn_vs_platform)p, NULL, 0, &len, NULL, 0) == -1,
          "NULL module not refused");
    CHECK(lcn_vs_emit("a", 0, (lcn_vs_platform)p, NULL, 0, &len, NULL, 0) == -1, "format 0");
    CHECK(lcn_vs_emit("a", 2, (lcn_vs_platform)p, NULL, 0, &len, NULL, 0) == -1, "format 2");
  }
  size_t len;
  CHECK(lcn_vs_emit("a", LCN_VS_FORMAT_1, (lcn_vs_platform)0, NULL, 0, &len, NULL, 0) == -1, "platform 0");
  CHECK(lcn_vs_emit("a", LCN_VS_FORMAT_1, (lcn_vs_platform)5, NULL, 0, &len, NULL, 0) == -1,
        "platform 5 (kept for darwin-x86_64, not in format 1)");
  CHECK(lcn_vs_platform_name((lcn_vs_platform)5) == NULL, "platform 5 has a name");
  CHECK(lcn_vs_platform_from_name("darwin-x86_64") == 0, "darwin-x86_64 is known");
  CHECK(lcn_vs_platform_from_name(NULL) == 0, "NULL platform name");
  CHECK(lcn_vs_host_platform() != 0, "this build's platform has no format 1");

  /* The error buffer is always terminated, however short. */
  char small[4] = {'x', 'x', 'x', 'x'};
  CHECK(lcn_vs_check_module_name("A", 0, small, sizeof small) == -1 && small[3] == '\0',
        "short error buffer");
  char one_byte[1] = {'x'};
  CHECK(lcn_vs_check_module_name("A", 0, one_byte, 1) == -1 && one_byte[0] == '\0', "one-byte error buffer");
  CHECK(lcn_vs_check_module_name("logos_x", 1, NULL, 0) == 0, "logos_x refused as a system name");

  /* The projection: INTERFACE l.666-670's examples, and a buffer too small. */
  char c[160];
  CHECK(lcn_vs_project_module("a__b", c, sizeof c) == 5 && strcmp(c, "a_U_b") == 0, "a__b: %s", c);
  CHECK(lcn_vs_project_module("a_", c, sizeof c) == 3 && strcmp(c, "a_U") == 0, "a_: %s", c);
  CHECK(lcn_vs_project_module("a_b", c, sizeof c) == 3 && strcmp(c, "a_b") == 0, "a_b: %s", c);
  CHECK(lcn_vs_project_module("a_b", c, 3) == -1, "a projection that does not fit");
  CHECK(lcn_vs_project_module("a_b", c, 4) == 3, "a projection that just fits");

  if (failures != 0) {
    fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  printf("units: ok\n");
  return 0;
}
