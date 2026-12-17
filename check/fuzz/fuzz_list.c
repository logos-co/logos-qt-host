/* libFuzzer: the trusted-native list's parser, and the check with the fuzzed bytes as a module
 * name against the parsed list. Built only by the flake's `fuzz` check (Linux, clang). */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lcn/stubcheck.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  lcn_tn_list *l = NULL;
  char err[256];
  memset(err, 'x', sizeof err);
  if (lcn_tn_parse((const char *)data, size, &l, err, sizeof err) != 0) {
    /* A refusal always has a NUL-terminated reason, and no list. */
    if (memchr(err, '\0', sizeof err) == NULL || l != NULL) __builtin_trap();
  }
  char module[80];
  size_t n = size < sizeof module - 1 ? size : sizeof module - 1;
  memcpy(module, data, n);
  module[n] = '\0';
  uint8_t digest[32] = {0};
  if (size >= 32) memcpy(digest, data + size - 32, 32);
  char reason[512];
  memset(reason, 'x', sizeof reason);
  lcn_sc_kind kind = 0;
  (void)lcn_sc_check(l, module, LCN_SC_HASH_SUITE, digest, 32, &kind, reason, sizeof reason);
  if (memchr(reason, '\0', sizeof reason) == NULL) __builtin_trap();
  lcn_tn_free(l);
  return 0;
}
