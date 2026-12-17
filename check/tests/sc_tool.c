/* sc-tool: the check and the list's parser, driven by the flake's checks (test build).
 *
 *   sc-tool names FILE               for each line of FILE (vs-names' "x"+hex names): the line and
 *                                    whether a list entry with that name is accepted ("ok"/"err")
 *   sc-tool check MODULE FILE [LIST] the check's answer for FILE's BLAKE3 digest under MODULE, with
 *                                    LIST as the trusted-native list; exit 0 for yes, 1 for no
 *   sc-tool parse LIST               the number of entries, or the error (exit 1) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blake3.h"
#include "lcn/stubcheck.h"

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

static int names(const char *path) {
  FILE *f = fopen(path, "r");
  if (f == NULL) {
    perror(path);
    return 2;
  }
  char line[512], entry[600];
  while (fgets(line, sizeof line, f) != NULL) {
    size_t n = strcspn(line, "\n");
    line[n] = '\0';
    if (line[0] != 'x' || (n - 1) % 2 != 0) {
      fprintf(stderr, "sc-tool: bad line %s\n", line);
      return 2;
    }
    size_t m = 0;
    for (size_t i = 1; i < n; i += 2) entry[m++] = (char)(hexval(line[i]) * 16 + hexval(line[i + 1]));
    static const char HEX[] = " 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n";
    memcpy(entry + m, HEX, sizeof HEX - 1);
    m += sizeof HEX - 1;
    lcn_tn_list *l = NULL;
    int rc = lcn_tn_parse(entry, m, &l, NULL, 0);
    lcn_tn_free(l);
    printf("%s %s\n", line, rc == 0 ? "ok" : "err");
  }
  fclose(f);
  return 0;
}

static int digest_of(const char *path, uint8_t out[32]) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    perror(path);
    return -1;
  }
  blake3_hasher h;
  blake3_hasher_init(&h);
  uint8_t buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) blake3_hasher_update(&h, buf, n);
  fclose(f);
  blake3_hasher_finalize(&h, out, 32);
  return 0;
}

int main(int argc, char **argv) {
  char err[512];
  if (argc == 3 && strcmp(argv[1], "names") == 0) return names(argv[2]);
  if (argc == 3 && strcmp(argv[1], "parse") == 0) {
    lcn_tn_list *l = NULL;
    if (lcn_tn_load_path(argv[2], &l, err, sizeof err) != 0) {
      printf("error: %s\n", err);
      return 1;
    }
    printf("entries: %zu\n", lcn_tn_count(l));
    lcn_tn_free(l);
    return 0;
  }
  if ((argc == 4 || argc == 5) && strcmp(argv[1], "check") == 0) {
    uint8_t d[32];
    if (digest_of(argv[3], d) != 0) return 2;
    lcn_tn_list *l = NULL;
    if (argc == 5 && lcn_tn_load_path(argv[4], &l, err, sizeof err) != 0) {
      printf("error: %s\n", err);
      return 2;
    }
    lcn_sc_kind kind = 0;
    int rc = lcn_sc_check(l, argv[2], LCN_SC_HASH_SUITE, d, 32, &kind, err, sizeof err);
    lcn_tn_free(l);
    if (rc == 0) {
      printf("yes: %s\n", kind == LCN_SC_STUB ? "stub" : "trusted-native");
      return 0;
    }
    printf("no: %s\n", err);
    return 1;
  }
  fprintf(stderr, "usage: sc-tool names FILE | check MODULE FILE [LIST] | parse LIST\n");
  return 2;
}
