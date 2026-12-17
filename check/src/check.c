/* The before-load check [G1152]: a view stub of a known format for this platform, or a pair on the
 * trusted-native list. docs/TRUSTED-NATIVE.md §3. */
#include <stdio.h>
#include <string.h>

#include "lcn/viewstub.h"
#include "list.h"

/* The stub formats this build accepts for its own platform. A later format is added here, and the
 * older ones stay for as long as an installed view uses them (docs/STUB-FORMAT.md §6). */
static const uint32_t FORMATS[] = {LCN_VS_FORMAT_1};
#define N_FORMATS (sizeof FORMATS / sizeof FORMATS[0])

static void hex(const uint8_t d[32], char out[65]) {
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; i++) {
    out[2 * i] = H[d[i] >> 4];
    out[2 * i + 1] = H[d[i] & 15];
  }
  out[64] = '\0';
}

static void say(char *reason, size_t reasonlen, const char *msg) {
  if (reason != NULL && reasonlen > 0) snprintf(reason, reasonlen, "%s", msg);
}

int lcn_sc_check(const lcn_tn_list *list, const char *module, const char *hash_suite, const uint8_t *digest,
                 size_t digest_len, lcn_sc_kind *kind, char *reason, size_t reasonlen) {
  char msg[512];
  if (module == NULL || hash_suite == NULL || digest == NULL) {
    say(reason, reasonlen, "the before-load check got no module, hash suite or digest");
    return 1;
  }
  if (strcmp(hash_suite, LCN_SC_HASH_SUITE) != 0 || digest_len != 32) {
    snprintf(msg, sizeof msg,
             "%.64s: digest of suite \"%.64s\" with %zu bytes; only " LCN_SC_HASH_SUITE
             " with 32 bytes is accepted",
             module, hash_suite, digest_len);
    say(reason, reasonlen, msg);
    return 1;
  }
  char got[65];
  hex(digest, got);

  /* A view stub: the emitter's bytes for this name, in each format this build knows. */
  lcn_vs_platform platform = lcn_vs_host_platform();
  char stub_note[300] = "";
  char why[160] = "";
  if (platform == LCN_VS_NO_PLATFORM) {
    snprintf(stub_note, sizeof stub_note, "this build has no stub format");
  } else if (lcn_vs_check_module_name(module, 0, why, sizeof why) != 0) {
    snprintf(stub_note, sizeof stub_note, "not a view's name (%s)", why);
  } else {
    size_t at = 0;
    for (size_t i = 0; i < N_FORMATS; i++) {
      uint8_t want[32];
      if (lcn_vs_digest(module, FORMATS[i], platform, want, why, sizeof why) != 0) {
        /* Refused all the same; the reason says why the stub's digest is missing. */
        int k = snprintf(stub_note + at, sizeof stub_note - at, "%sformat %u: %s", at ? "; " : "",
                         (unsigned)FORMATS[i], why);
        if (k > 0) at += (size_t)k < sizeof stub_note - at ? (size_t)k : sizeof stub_note - at - 1;
        continue;
      }
      if (memcmp(want, digest, 32) == 0) {
        if (kind != NULL) *kind = LCN_SC_STUB;
        say(reason, reasonlen, "");
        return 0;
      }
      char w[65];
      hex(want, w);
      int k = snprintf(stub_note + at, sizeof stub_note - at, "%sformat %u for %s is %s", at ? "; " : "",
                       (unsigned)FORMATS[i], lcn_vs_platform_name(platform), w);
      if (k > 0) at += (size_t)k < sizeof stub_note - at ? (size_t)k : sizeof stub_note - at - 1;
    }
  }

  /* The publisher's own native code, named on the list. */
  if (tn_contains(list, module, digest)) {
    if (kind != NULL) *kind = LCN_SC_TRUSTED_NATIVE;
    say(reason, reasonlen, "");
    return 0;
  }
  /* The stub digests last: with more formats they grow, and the kit clips the end (512 bytes). */
  snprintf(msg, sizeof msg,
           "%.64s: digest %s is not on the trusted-native list (%zu entries) and is not a view stub (%s)",
           module, got, lcn_tn_count(list), stub_note);
  say(reason, reasonlen, msg);
  return 1;
}
