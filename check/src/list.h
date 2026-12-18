/* list.h: the trusted-native list's representation and the shared helpers. Internal. */
#ifndef LCN_SC_LIST_H
#define LCN_SC_LIST_H

#include <stdio.h>
#ifdef _WIN32
#include <wchar.h>
#endif

#include "lcn/stubcheck.h"

/* tn_open's errno for a file that is not a regular file of at most LCN_TN_MAX_BYTES, and for a
 * name that exists but opens as "no such file" (a link to nothing): a broken install, not a
 * missing list. */
#define TN_NOT_REGULAR (-1000)
#define TN_DANGLING (-1001)

typedef struct {
  char module[65];
  uint8_t digest[32];
} tn_entry;

struct lcn_tn_list {
  tn_entry *e;
  size_t n, cap;
};

void tn_err(char *err, size_t errlen, const char *fmt, ...)
#if defined(__MINGW32__)
    /* gnu_printf under __USE_MINGW_ANSI_STDIO, which the build sets (%zu) */
    __attribute__((format(__MINGW_PRINTF_FORMAT, 3, 4)))
#elif defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

int tn_parse(const char *bytes, size_t len, lcn_tn_list **out, char *err, size_t errlen);

/* `f` is the opened list or NULL with `open_errno`; `shown` names the file in messages. Closes `f`. */
int tn_load_file(FILE *f, int open_errno, const char *shown, lcn_tn_list **out, char *err, size_t errlen);

int em_parse(const char *bytes, size_t len, char *module_out, size_t module_cap, char *err, size_t errlen);

/* `f` is the opened embedder-module file or NULL with `open_errno`. Returns 1/0/-1. Closes `f`. */
int em_load_file(FILE *f, int open_errno, const char *shown, char *module_out, size_t module_cap, char *err,
                 size_t errlen);

/* Opens `path`: a regular file of at most `max_bytes`, or NULL with *open_errno. */
#ifdef _WIN32
FILE *tn_open_max(const wchar_t *path, size_t max_bytes, int *open_errno);
#else
FILE *tn_open_max(const char *path, size_t max_bytes, int *open_errno);
#endif

int tn_contains(const lcn_tn_list *list, const char *module, const uint8_t digest[32]);

#endif
