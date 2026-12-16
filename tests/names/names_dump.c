/* vs-names: the emitter's name rules and projection, for the exhaustive comparison with
 * logos-sdk-common's `checkModuleName` and `projectModule` (names_ref.nim, nix/checks.nix).
 *
 *   vs-names list        every candidate, one per line, as "x" followed by its bytes in hex
 *   vs-names check FILE  for each line of FILE: the line, the answer without and with `system`
 *                        ("ok" or "err"), and the projection when the system answer is "ok" */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lcn/viewstub.h"

static void put(const char *s, size_t n) {
  putchar('x');
  for (size_t i = 0; i < n; i++) printf("%02x", (unsigned char)s[i]);
  putchar('\n');
}

static void put_repeat(const char *head, char c, size_t n) {
  char buf[200];
  size_t h = strlen(head);
  memcpy(buf, head, h);
  memset(buf + h, c, n);
  put(buf, h + n);
}

static int list(void) {
  /* Every string of 1 to 6 characters over {a, 0, _, A}: 5,460. */
  static const char ALPHABET[4] = {'a', '0', '_', 'A'};
  char s[6];
  for (int len = 1; len <= 6; len++) {
    int total = 1;
    for (int i = 0; i < len; i++) total *= 4;
    for (int k = 0; k < total; k++) {
      int v = k;
      for (int i = len - 1; i >= 0; i--) {
        s[i] = ALPHABET[v % 4];
        v /= 4;
      }
      put(s, (size_t)len);
    }
  }
  /* The edges: lengths around 64 bytes, the reserved words, `logos_`, other bytes. */
  static const char *const EDGES[] = {
      "",           "a_call_b",  "a_call_",    "_call_", "call_",  "a_callb", "x_call", "a_publish_b",
      "a_publish_", "publish_x", "a_publishx", "logos",  "logos_", "logos_x", "logosx", "xlogos_",
      "logos__x",   "a\xc3\xa9", "a\x7f",      "a b",    "a-b",    "a.b",     "a\xff",  "\xff",
      "0a",         "9",         "z9_",        "a\t",    "a\n"};
  for (size_t i = 0; i < sizeof EDGES / sizeof EDGES[0]; i++) put(EDGES[i], strlen(EDGES[i]));
  for (size_t n = 62; n <= 66; n++) {
    put_repeat("", 'a', n);
    put_repeat("a", '_', n - 1);
    put_repeat("logos_", 'b', n - 6);
    put_repeat("b", '9', n - 1);
  }
  put_repeat("a_call_", 'c', 57);
  return 0;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

static int check(const char *path) {
  FILE *f = fopen(path, "r");
  if (f == NULL) {
    perror(path);
    return 1;
  }
  char line[512];
  while (fgets(line, sizeof line, f) != NULL) {
    size_t n = strcspn(line, "\n");
    line[n] = '\0';
    if (line[0] != 'x' || (n - 1) % 2 != 0) {
      fprintf(stderr, "vs-names: bad line %s\n", line);
      return 1;
    }
    char name[256];
    size_t m = 0;
    for (size_t i = 1; i < n; i += 2) {
      int hi = hexval(line[i]), lo = hexval(line[i + 1]);
      if (hi < 0 || lo < 0 || m + 1 >= sizeof name) {
        fprintf(stderr, "vs-names: bad line %s\n", line);
        return 1;
      }
      name[m++] = (char)(hi * 16 + lo);
    }
    name[m] = '\0';
    int a = lcn_vs_check_module_name(name, 0, NULL, 0);
    int b = lcn_vs_check_module_name(name, 1, NULL, 0);
    char c[200];
    printf("%s %s %s ", line, a == 0 ? "ok" : "err", b == 0 ? "ok" : "err");
    if (b == 0) {
      if (lcn_vs_project_module(name, c, sizeof c) < 0) return 1;
      printf("%s\n", c);
    } else {
      printf("-\n");
    }
  }
  fclose(f);
  return 0;
}

int main(int argc, char **argv) {
  if (argc == 2 && strcmp(argv[1], "list") == 0) return list();
  if (argc == 3 && strcmp(argv[1], "check") == 0) return check(argv[2]);
  fprintf(stderr, "usage: vs-names list | vs-names check FILE\n");
  return 2;
}
