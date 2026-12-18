/* The trusted-native list: its syntax, read strictly, and the file read once [G1153, G1154].
 * docs/TRUSTED-NATIVE.md §2. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lcn/viewstub.h"
#include "list.h"

void tn_err(char *err, size_t errlen, const char *fmt, ...) {
  if (err == NULL || errlen == 0) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(err, errlen, fmt, ap);
  va_end(ap);
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1; /* upper-case hex is refused: one spelling per digest */
}

/* Parses `len` bytes. Every line ends with LF; a line is empty, a comment (`#` first), or
 * `<module> SP <64 lowercase hex>`. Any other byte or line fails the whole list. */
int tn_parse(const char *bytes, size_t len, lcn_tn_list **out, char *err, size_t errlen) {
  *out = NULL;
  if (len > LCN_TN_MAX_BYTES) {
    tn_err(err, errlen, "trusted-native list: larger than %u bytes", LCN_TN_MAX_BYTES);
    return -1;
  }
  lcn_tn_list *l = calloc(1, sizeof *l);
  if (l == NULL) {
    tn_err(err, errlen, "trusted-native list: out of memory");
    return -1;
  }
  size_t line = 0, pos = 0;
  while (pos < len) {
    line++;
    const char *s = bytes + pos;
    const char *nl = memchr(s, '\n', len - pos);
    if (nl == NULL) {
      tn_err(err, errlen, "trusted-native list: line %zu does not end with LF", line);
      goto fail;
    }
    size_t n = (size_t)(nl - s);
    pos += n + 1;
    for (size_t i = 0; i < n; i++) {
      unsigned char c = (unsigned char)s[i];
      if (c < 0x20 || c > 0x7e) {
        tn_err(err, errlen, "trusted-native list: line %zu has byte 0x%02x (only printable ASCII and LF)",
               line, c);
        goto fail;
      }
    }
    if (n == 0 || s[0] == '#') continue;
    const char *sp = memchr(s, ' ', n);
    if (sp == NULL || (size_t)(sp - s) > 64 || n - (size_t)(sp - s) - 1 != 64) {
      tn_err(err, errlen, "trusted-native list: line %zu is not \"<module> <64 lowercase hex digits>\"",
             line);
      goto fail;
    }
    size_t mlen = (size_t)(sp - s);
    char module[65];
    memcpy(module, s, mlen);
    module[mlen] = '\0';
    char why[160];
    /* [SPEC RUNTIME l.284-285] System names are allowed: the list is the publisher's. */
    if (lcn_vs_check_module_name(module, 1, why, sizeof why) != 0) {
      tn_err(err, errlen, "trusted-native list: line %zu: %s", line, why);
      goto fail;
    }
    uint8_t digest[32];
    for (int i = 0; i < 32; i++) {
      int hi = hexval(sp[1 + 2 * i]), lo = hexval(sp[2 + 2 * i]);
      if (hi < 0 || lo < 0) {
        tn_err(err, errlen, "trusted-native list: line %zu: the digest is not 64 lowercase hex digits", line);
        goto fail;
      }
      digest[i] = (uint8_t)(hi * 16 + lo);
    }
    for (size_t k = 0; k < l->n; k++) {
      if (strcmp(l->e[k].module, module) == 0 && memcmp(l->e[k].digest, digest, 32) == 0) {
        tn_err(err, errlen, "trusted-native list: line %zu repeats an earlier entry", line);
        goto fail;
      }
    }
    if (l->n == LCN_TN_MAX_ENTRIES) {
      tn_err(err, errlen, "trusted-native list: more than %u entries", LCN_TN_MAX_ENTRIES);
      goto fail;
    }
    if (l->n == l->cap) {
      size_t cap = l->cap == 0 ? 16 : l->cap * 2;
      tn_entry *e = realloc(l->e, cap * sizeof *e);
      if (e == NULL) {
        tn_err(err, errlen, "trusted-native list: out of memory");
        goto fail;
      }
      l->e = e;
      l->cap = cap;
    }
    memcpy(l->e[l->n].module, module, mlen + 1);
    memcpy(l->e[l->n].digest, digest, 32);
    l->n++;
  }
  *out = l;
  return 0;
fail:
  lcn_tn_free(l);
  return -1;
}

/* Reads the opened list: a missing file is an empty list; anything else that fails, or a file that
 * is not a regular file of at most LCN_TN_MAX_BYTES, is an error. */
int tn_load_file(FILE *f, int open_errno, const char *shown, lcn_tn_list **out, char *err, size_t errlen) {
  *out = NULL;
  if (f == NULL) {
    if (open_errno == ENOENT) return tn_parse("", 0, out, err, errlen);
    if (open_errno == TN_DANGLING) {
      tn_err(err, errlen, "trusted-native list %s: a link to nothing", shown);
      return -1;
    }
    if (open_errno == TN_NOT_REGULAR) {
      tn_err(err, errlen, "trusted-native list %s: not a regular file of at most %u bytes", shown,
             LCN_TN_MAX_BYTES);
      return -1;
    }
    tn_err(err, errlen, "trusted-native list %s: %s", shown, strerror(open_errno));
    return -1;
  }
  char *buf = malloc(LCN_TN_MAX_BYTES + 1);
  if (buf == NULL) {
    fclose(f);
    tn_err(err, errlen, "trusted-native list: out of memory");
    return -1;
  }
  size_t n = fread(buf, 1, LCN_TN_MAX_BYTES + 1, f);
  int bad = ferror(f);
  fclose(f);
  if (bad) {
    free(buf);
    tn_err(err, errlen, "trusted-native list %s: cannot be read", shown);
    return -1;
  }
  int rc = tn_parse(buf, n, out, err, errlen);
  free(buf);
  return rc;
}

void lcn_tn_free(lcn_tn_list *list) {
  if (list == NULL) return;
  free(list->e);
  free(list);
}

size_t lcn_tn_count(const lcn_tn_list *list) { return list == NULL ? 0 : list->n; }

size_t lcn_tn_distinct_modules(const lcn_tn_list *list, const char **sole_module_out) {
  if (sole_module_out != NULL) *sole_module_out = NULL;
  if (list == NULL || list->n == 0) return 0;
  size_t distinct = 0;
  for (size_t i = 0; i < list->n; i++) {
    int seen = 0;
    for (size_t j = 0; j < i; j++) {
      if (strcmp(list->e[j].module, list->e[i].module) == 0) {
        seen = 1;
        break;
      }
    }
    if (!seen) distinct++;
  }
  if (distinct == 1 && sole_module_out != NULL) *sole_module_out = list->e[0].module;
  return distinct;
}

int em_parse(const char *bytes, size_t len, char *module_out, size_t module_cap, char *err, size_t errlen) {
  if (module_out != NULL && module_cap > 0) module_out[0] = '\0';
  if (module_out == NULL || module_cap < 65) {
    tn_err(err, errlen, "embedder-module: output buffer too small");
    return -1;
  }
  if (len > LCN_EM_MAX_BYTES) {
    tn_err(err, errlen, "embedder-module: larger than %u bytes", LCN_EM_MAX_BYTES);
    return -1;
  }
  char found[65];
  found[0] = '\0';
  size_t line = 0, pos = 0;
  while (pos < len) {
    line++;
    const char *s = bytes + pos;
    const char *nl = memchr(s, '\n', len - pos);
    if (nl == NULL) {
      tn_err(err, errlen, "embedder-module: line %zu does not end with LF", line);
      return -1;
    }
    size_t n = (size_t)(nl - s);
    pos += n + 1;
    for (size_t i = 0; i < n; i++) {
      unsigned char c = (unsigned char)s[i];
      if (c < 0x20 || c > 0x7e) {
        tn_err(err, errlen, "embedder-module: line %zu has byte 0x%02x (only printable ASCII and LF)", line,
               c);
        return -1;
      }
    }
    if (n == 0) continue;
    if (s[n - 1] == ' ') {
      tn_err(err, errlen, "embedder-module: line %zu has trailing space", line);
      return -1;
    }
    if (s[0] == '#') continue;
    if (n > 64) {
      tn_err(err, errlen, "embedder-module: line %zu is longer than 64 bytes", line);
      return -1;
    }
    if (found[0] != '\0') {
      tn_err(err, errlen, "embedder-module: line %zu names a second module (only one allowed)", line);
      return -1;
    }
    memcpy(found, s, n);
    found[n] = '\0';
    char why[160];
    if (lcn_vs_check_module_name(found, 1, why, sizeof why) != 0) {
      tn_err(err, errlen, "embedder-module: line %zu: %s", line, why);
      return -1;
    }
  }
  if (found[0] == '\0') {
    tn_err(err, errlen, "embedder-module: no module name");
    return -1;
  }
  memcpy(module_out, found, strlen(found) + 1);
  return 1;
}

int em_load_file(FILE *f, int open_errno, const char *shown, char *module_out, size_t module_cap, char *err,
                 size_t errlen) {
  if (module_out != NULL && module_cap > 0) module_out[0] = '\0';
  if (f == NULL) {
    if (open_errno == ENOENT) return 0;
    if (open_errno == TN_DANGLING) {
      tn_err(err, errlen, "embedder-module %s: a link to nothing", shown);
      return -1;
    }
    if (open_errno == TN_NOT_REGULAR) {
      tn_err(err, errlen, "embedder-module %s: not a regular file of at most %u bytes", shown,
             LCN_EM_MAX_BYTES);
      return -1;
    }
    tn_err(err, errlen, "embedder-module %s: %s", shown, strerror(open_errno));
    return -1;
  }
  char buf[LCN_EM_MAX_BYTES + 2];
  size_t n = fread(buf, 1, LCN_EM_MAX_BYTES + 1, f);
  int bad = ferror(f);
  fclose(f);
  if (bad) {
    tn_err(err, errlen, "embedder-module %s: cannot be read", shown);
    return -1;
  }
  return em_parse(buf, n, module_out, module_cap, err, errlen);
}

int tn_contains(const lcn_tn_list *list, const char *module, const uint8_t digest[32]) {
  if (list == NULL) return 0;
  for (size_t k = 0; k < list->n; k++)
    if (strcmp(list->e[k].module, module) == 0 && memcmp(list->e[k].digest, digest, 32) == 0) return 1;
  return 0;
}
