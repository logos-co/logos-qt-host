/* The check's units, against the test build (LCN_STUBCHECK_TESTING): the list's syntax, accepted and
 * refused; the check's answers and reasons; several threads at once. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lcn/stubcheck.h"
#include "lcn/viewstub.h"

#if !defined(_WIN32)
#include <pthread.h>
#endif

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

#define HEX64 "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
#define HEX64B "ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100"

static const uint8_t DIGEST_A[32] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa,
                                     0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55,
                                     0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};

static int parses(const char *text, size_t *count) {
  lcn_tn_list *l = NULL;
  char err[256] = "";
  int rc = lcn_tn_parse(text, strlen(text), &l, err, sizeof err);
  if (rc == 0 && count != NULL) *count = lcn_tn_count(l);
  if (rc != 0 && err[0] == '\0') failures++, fprintf(stderr, "FAIL: a refusal with no reason\n");
  lcn_tn_free(l);
  return rc;
}

static void syntax(void) {
  size_t n = 99;
  CHECK(parses("", &n) == 0 && n == 0, "empty list");
  CHECK(parses("# a comment\n\n", &n) == 0 && n == 0, "comments and empty lines");
  CHECK(parses("wallet " HEX64 "\n", &n) == 0 && n == 1, "one entry");
  CHECK(parses("wallet " HEX64 "\nwallet " HEX64B "\n# two versions\nchat " HEX64 "\n", &n) == 0 && n == 3,
        "versions and modules");
  CHECK(parses("logos_core_ui " HEX64 "\n", &n) == 0 && n == 1, "a system name: the list is the publisher's");
  CHECK(parses("a__b_ " HEX64 "\n", &n) == 0, "underscores");
  CHECK(parses("abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl " HEX64 "\n", &n) == 0,
        "a 64-byte name");

  static const char *const BAD[] = {
      "wallet " HEX64,                                                                 /* no LF at the end */
      "wallet " HEX64 "\r\n",                                                          /* CR */
      "wallet\t" HEX64 "\n",                                                           /* tab */
      "wallet " HEX64 " \n",                                                           /* trailing space */
      "wallet  " HEX64 "\n",                                                           /* two spaces */
      " wallet " HEX64 "\n",                                                           /* leading space */
      "wallet 00112233445566778899AABBCCDDEEFF00112233445566778899aabbccddeeff\n",     /* upper case */
      "wallet 00112233445566778899aabbccddeeff00112233445566778899aabbccddeef\n",      /* 63 digits */
      "wallet 00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff0\n",    /* 65 */
      "wallet\n",                                                                      /* no digest */
      HEX64 "\n",                                                                      /* no name */
      "Wallet " HEX64 "\n",                                                            /* not a module name */
      "a_call_b " HEX64 "\n",                                                          /* reserved */
      "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklm " HEX64 "\n", /* 65 bytes */
      "wallet " HEX64 "\nwallet " HEX64 "\n",                                          /* a repeated entry */
      "w\xc3\xa9 " HEX64 "\n",                                                         /* non-ASCII */
      "# comment \x01\n", /* a control byte in a comment */
      "x\n",              /* an unknown line */
  };
  for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++)
    CHECK(parses(BAD[i], NULL) != 0, "bad list %zu accepted", i);

  /* A NUL inside. */
  lcn_tn_list *l = NULL;
  const char nul[] = "wallet " HEX64 "\n\0\n";
  CHECK(lcn_tn_parse(nul, sizeof nul - 1, &l, NULL, 0) != 0, "a NUL byte accepted");
  lcn_tn_free(l);

  /* The limits: 4096 entries, 1 MiB. */
  size_t cap = (LCN_TN_MAX_ENTRIES + 1) * 80 + 1;
  char *big = malloc(cap);
  size_t at = 0;
  for (unsigned i = 0; i < LCN_TN_MAX_ENTRIES; i++)
    at += (size_t)snprintf(big + at, cap - at, "m%u " HEX64 "\n", i);
  CHECK(lcn_tn_parse(big, at, &l, NULL, 0) == 0 && lcn_tn_count(l) == LCN_TN_MAX_ENTRIES, "4096 entries");
  lcn_tn_free(l);
  l = NULL;
  at += (size_t)snprintf(big + at, cap - at, "m%u " HEX64 "\n", LCN_TN_MAX_ENTRIES);
  CHECK(lcn_tn_parse(big, at, &l, NULL, 0) != 0, "4097 entries accepted");
  free(big);
  big = malloc(LCN_TN_MAX_BYTES + 2);
  memset(big, '\n', LCN_TN_MAX_BYTES + 2);
  CHECK(lcn_tn_parse(big, LCN_TN_MAX_BYTES, &l, NULL, 0) == 0, "1 MiB of empty lines");
  lcn_tn_free(l);
  l = NULL;
  CHECK(lcn_tn_parse(big, LCN_TN_MAX_BYTES + 1, &l, NULL, 0) != 0, "more than 1 MiB accepted");
  free(big);
}

static lcn_tn_list *list_of(const char *text) {
  lcn_tn_list *l = NULL;
  if (lcn_tn_parse(text, strlen(text), &l, NULL, 0) != 0) failures++;
  return l;
}

static void answers(void) {
  lcn_vs_platform p = lcn_vs_host_platform();
  uint8_t stub[32];
  char reason[512];
  lcn_sc_kind kind = 0;
  CHECK(lcn_vs_digest("chat_view", LCN_VS_FORMAT_1, p, stub, NULL, 0) == 0, "digest");

  /* The stub of this platform: yes, with no list at all. */
  CHECK(lcn_sc_check(NULL, "chat_view", LCN_SC_HASH_SUITE, stub, 32, &kind, reason, sizeof reason) == 0 &&
            kind == LCN_SC_STUB && reason[0] == '\0',
        "the stub refused: %s", reason);
  /* Another name's stub, or another platform's: no. */
  CHECK(lcn_sc_check(NULL, "chat_view2", LCN_SC_HASH_SUITE, stub, 32, &kind, reason, sizeof reason) != 0,
        "another name's stub accepted");
  for (int q = LCN_VS_DARWIN_ARM64; q <= LCN_VS_WINDOWS_X86_64; q++) {
    if (q == (int)p) continue;
    uint8_t other[32];
    lcn_vs_digest("chat_view", LCN_VS_FORMAT_1, (lcn_vs_platform)q, other, NULL, 0);
    CHECK(lcn_sc_check(NULL, "chat_view", LCN_SC_HASH_SUITE, other, 32, &kind, reason, sizeof reason) != 0,
          "platform %d's stub accepted here", q);
  }
  /* Anything else: no, and the reason names the module, the digest, the stub's digest and the list. */
  CHECK(lcn_sc_check(NULL, "wallet", LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) != 0,
        "an unknown library accepted");
  char want[65];
  for (int i = 0; i < 32; i++) snprintf(want + 2 * i, 3, "%02x", stub[i]);
  CHECK(strstr(reason, "wallet") && strstr(reason, HEX64) && strstr(reason, "trusted-native list") &&
            strstr(reason, "format 1"),
        "the reason: %s", reason);
  CHECK(strlen(reason) < 512, "the reason is %zu bytes", strlen(reason));
  CHECK(lcn_sc_check(NULL, "chat_view", LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) != 0 &&
            strstr(reason, want) != NULL,
        "the stub's digest in the reason: %s", reason);

  /* On the list: yes, for that pair only. */
  lcn_tn_list *l = list_of("wallet " HEX64 "\nlogos_sys " HEX64 "\n");
  CHECK(lcn_sc_check(l, "wallet", LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) == 0 &&
            kind == LCN_SC_TRUSTED_NATIVE,
        "a listed pair refused: %s", reason);
  CHECK(lcn_sc_check(l, "logos_sys", LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) == 0 &&
            kind == LCN_SC_TRUSTED_NATIVE,
        "a listed system module refused: %s", reason);
  CHECK(lcn_sc_check(l, "chat", LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) != 0,
        "a listed digest under another name accepted");
  CHECK(lcn_sc_check(l, "chat_view", LCN_SC_HASH_SUITE, stub, 32, &kind, reason, sizeof reason) == 0 &&
            kind == LCN_SC_STUB,
        "the stub refused with a list");

  /* Only the BLAKE3-256 suite with 32 bytes. */
  CHECK(lcn_sc_check(l, "wallet", "blake3-256", DIGEST_A, 32, &kind, reason, sizeof reason) != 0,
        "another suite name accepted");
  CHECK(lcn_sc_check(l, "wallet", LCN_SC_HASH_SUITE, DIGEST_A, 31, &kind, reason, sizeof reason) != 0,
        "31 bytes accepted");
  CHECK(lcn_sc_check(l, NULL, LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) != 0,
        "no module");
  CHECK(lcn_sc_check(l, "wallet", NULL, DIGEST_A, 32, &kind, reason, sizeof reason) != 0, "no suite");
  CHECK(lcn_sc_check(l, "wallet", LCN_SC_HASH_SUITE, NULL, 32, &kind, reason, sizeof reason) != 0,
        "no digest");

  /* A short reason buffer: cut, NUL-terminated. The reason's order: the list (with its size) first,
   * the stub digests last, where the kit's 512-byte clip would cut. */
  char small[8];
  CHECK(lcn_sc_check(l, "wallet", LCN_SC_HASH_SUITE, DIGEST_A, 32, NULL, small, sizeof small) == 0,
        "a listed pair refused with a short buffer");
  CHECK(lcn_sc_check(l, "other", LCN_SC_HASH_SUITE, DIGEST_A, 32, NULL, small, sizeof small) != 0 &&
            strlen(small) == sizeof small - 1,
        "the reason is not cut to its buffer");
  CHECK(lcn_sc_check(l, "other", LCN_SC_HASH_SUITE, DIGEST_A, 32, NULL, reason, sizeof reason) != 0 &&
            strstr(reason,
                   "not on the trusted-native list (2 entries) and is not a view stub (format 1 for ") !=
                NULL,
        "the reason's order: %s", reason);
  CHECK(lcn_sc_check(NULL, "other", LCN_SC_HASH_SUITE, DIGEST_A, 32, NULL, reason, sizeof reason) != 0 &&
            strstr(reason, "(0 entries)") != NULL,
        "no list: %s", reason);
  CHECK(lcn_sc_check(l, "other", LCN_SC_HASH_SUITE, DIGEST_A, 32, NULL, NULL, 0) != 0, "no reason buffer");
  lcn_tn_free(l);
}

#if !defined(_WIN32)
struct worker {
  const lcn_tn_list *l;
  int bad;
};

static void *work(void *arg) {
  struct worker *w = arg;
  lcn_vs_platform p = lcn_vs_host_platform();
  char name[32], reason[512];
  for (int i = 0; i < 200; i++) {
    snprintf(name, sizeof name, "view_%d", i % 17);
    uint8_t d[32];
    lcn_vs_digest(name, LCN_VS_FORMAT_1, p, d, NULL, 0);
    lcn_sc_kind kind = 0;
    if (lcn_sc_check(w->l, name, LCN_SC_HASH_SUITE, d, 32, &kind, reason, sizeof reason) != 0 ||
        kind != LCN_SC_STUB)
      w->bad++;
    if (lcn_sc_check(w->l, "wallet", LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) != 0 ||
        kind != LCN_SC_TRUSTED_NATIVE)
      w->bad++;
    if (lcn_sc_check(w->l, name, LCN_SC_HASH_SUITE, DIGEST_A, 32, &kind, reason, sizeof reason) == 0)
      w->bad++;
  }
  return NULL;
}

static void threads(void) {
  lcn_tn_list *l = list_of("wallet " HEX64 "\n");
  pthread_t t[8];
  struct worker w[8];
  for (int i = 0; i < 8; i++) {
    w[i].l = l;
    w[i].bad = 0;
    pthread_create(&t[i], NULL, work, &w[i]);
  }
  for (int i = 0; i < 8; i++) {
    pthread_join(t[i], NULL);
    CHECK(w[i].bad == 0, "thread %d: %d wrong answers", i, w[i].bad);
  }
  lcn_tn_free(l);
}
#endif

static void distinct_and_embedder_module(void) {
  const char *sole = "sentinel";
  CHECK(lcn_tn_distinct_modules(NULL, &sole) == 0 && sole == NULL, "null list distinct modules");

  lcn_tn_list *empty = list_of("");
  sole = "sentinel";
  CHECK(lcn_tn_distinct_modules(empty, &sole) == 0 && sole == NULL, "empty list distinct modules");
  lcn_tn_free(empty);

  /* Two digests for the same sole module -> 1 distinct module [Q4-C4, G1222]. */
  lcn_tn_list *one_two_digests = list_of("shell_ui " HEX64 "\nshell_ui " HEX64B "\n");
  sole = NULL;
  CHECK(lcn_tn_distinct_modules(one_two_digests, &sole) == 1 && sole != NULL && strcmp(sole, "shell_ui") == 0,
        "two digests for same sole module");
  lcn_tn_free(one_two_digests);

  lcn_tn_list *two = list_of("shell_ui " HEX64 "\nother_native " HEX64B "\n");
  sole = "sentinel";
  CHECK(lcn_tn_distinct_modules(two, &sole) == 2 && sole == NULL, "two distinct modules");
  lcn_tn_free(two);

  char mod[65] = "";
  char err[256] = "";
  CHECK(lcn_em_parse("shell_ui\n", 9, mod, sizeof mod, err, sizeof err) == 1 && strcmp(mod, "shell_ui") == 0,
        "valid embedder-module");
  CHECK(lcn_em_parse("# comment\n\nlogos_shell\n# tail\n", 30, mod, sizeof mod, err, sizeof err) == 1 &&
            strcmp(mod, "logos_shell") == 0,
        "valid embedder-module with comments and blank lines");

  static const char *const BAD_EM[] = {
      "",                        /* empty */
      "# only\n\n",              /* no module */
      "shell_ui",                /* missing LF */
      "shell_ui\r\n",            /* CR */
      "shell_ui \n",             /* trailing space */
      " shell_ui\n",             /* leading space */
      "# trailing \nshell_ui\n", /* comment trailing space */
      "Shell_ui\n",              /* invalid module name */
      "a_call_b\n",              /* reserved name */
      "a\nb\n",                  /* two modules */
      "w\xc3\xa9\n",             /* non-ASCII */
      "a\tb\n",                  /* tab */
  };
  for (size_t i = 0; i < sizeof BAD_EM / sizeof BAD_EM[0]; i++) {
    err[0] = '\0';
    CHECK(lcn_em_parse(BAD_EM[i], strlen(BAD_EM[i]), mod, sizeof mod, err, sizeof err) == -1 &&
              err[0] != '\0',
          "bad embedder-module %zu accepted", i);
  }
  const char em_nul[] = "shell_ui\n\0\n";
  CHECK(lcn_em_parse(em_nul, sizeof em_nul - 1, mod, sizeof mod, err, sizeof err) == -1,
        "embedder-module with NUL accepted");
  char too_big[LCN_EM_MAX_BYTES + 2];
  memset(too_big, '\n', sizeof too_big);
  CHECK(lcn_em_parse(too_big, LCN_EM_MAX_BYTES + 1, mod, sizeof mod, err, sizeof err) == -1,
        "embedder-module > 256 bytes accepted");
  CHECK(lcn_em_parse("shell_ui\n", 9, mod, 10, err, sizeof err) == -1, "small output buffer rejected");
}

int main(void) {
  syntax();
  answers();
  distinct_and_embedder_module();
#if !defined(_WIN32)
  threads();
#endif
  if (failures != 0) {
    fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  printf("check units: ok\n");
  return 0;
}
