/* Where the trusted-native list is: beside the program, found from the program's own path, never
 * from argv[0], the environment or a configuration [G1153]. docs/TRUSTED-NATIVE.md §1. */
#if defined(__linux__)
#define _GNU_SOURCE
#elif !defined(_WIN32) && !defined(__APPLE__)
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "list.h"

#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifdef _WIN32
FILE *tn_open(const wchar_t *path, int *open_errno) {
  FILE *f = _wfopen(path, L"rb");
  if (f == NULL) {
    *open_errno = errno;
    /* GetFileAttributesW does not follow a link: something is there. */
    if (errno == ENOENT && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) *open_errno = TN_DANGLING;
    return NULL;
  }
  struct _stat64 st;
  if (_fstat64(_fileno(f), &st) != 0 || (st.st_mode & _S_IFMT) != _S_IFREG ||
      st.st_size > (__int64)LCN_TN_MAX_BYTES) {
    fclose(f);
    *open_errno = TN_NOT_REGULAR;
    return NULL;
  }
  return f;
}
#else
FILE *tn_open(const char *path, int *open_errno) {
  /* Non-blocking, so a FIFO in its place cannot stall the start; then only a regular file. */
  int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
  if (fd < 0) {
    *open_errno = errno;
    /* lstat does not follow a link: something is there. */
    struct stat lst;
    if (errno == ENOENT && lstat(path, &lst) == 0) *open_errno = TN_DANGLING;
    return NULL;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (off_t)LCN_TN_MAX_BYTES) {
    close(fd);
    *open_errno = TN_NOT_REGULAR;
    return NULL;
  }
  FILE *f = fdopen(fd, "rb");
  if (f == NULL) {
    *open_errno = errno;
    close(fd);
  }
  return f;
}
#endif

#ifdef _WIN32
int lcn_tn_load_beside_program(lcn_tn_list **out, char *err, size_t errlen) {
  *out = NULL;
  wchar_t path[32768];
  DWORD n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof path / sizeof path[0]));
  if (n == 0 || n >= sizeof path / sizeof path[0]) {
    tn_err(err, errlen, "trusted-native list: the program's path is unknown");
    return -1;
  }
  wchar_t *slash = wcsrchr(path, L'\\');
  const wchar_t name[] = L"" LCN_TN_FILE_NAME;
  if (slash == NULL || (size_t)(slash + 1 - path) + wcslen(name) + 1 > sizeof path / sizeof path[0]) {
    tn_err(err, errlen, "trusted-native list: the program's folder is unknown");
    return -1;
  }
  wcscpy(slash + 1, name);
  int e = 0;
  FILE *f = tn_open(path, &e);
  return tn_load_file(f, e, "beside the program", out, err, errlen);
}
#else
/* The program's own path, resolved: /proc/self/exe on Linux, _NSGetExecutablePath on macOS. */
static int program_path(char out[PATH_MAX]) {
#if defined(__APPLE__)
  char raw[PATH_MAX];
  uint32_t size = sizeof raw;
  if (_NSGetExecutablePath(raw, &size) != 0) return -1;
  return realpath(raw, out) == NULL ? -1 : 0;
#elif defined(__linux__)
  return realpath("/proc/self/exe", out) == NULL ? -1 : 0;
#else
  (void)out;
  return -1;
#endif
}

int lcn_tn_load_beside_program(lcn_tn_list **out, char *err, size_t errlen) {
  *out = NULL;
  char exe[PATH_MAX], path[PATH_MAX + 64];
  if (program_path(exe) != 0) {
    tn_err(err, errlen, "trusted-native list: the program's path is unknown");
    return -1;
  }
  char *slash = strrchr(exe, '/');
  if (slash == NULL) {
    tn_err(err, errlen, "trusted-native list: the program's folder is unknown");
    return -1;
  }
  *slash = '\0'; /* exe is now the program's folder */
#if defined(__APPLE__)
  /* X.app/Contents/MacOS/<program>: the list is X.app/Contents/Resources/trusted-native.list. */
  size_t dl = strlen(exe);
  const char tail[] = "/Contents/MacOS";
  size_t tl = sizeof tail - 1;
  if (dl > tl && strcmp(exe + dl - tl, tail) == 0 && dl - tl >= 4 &&
      strncmp(exe + dl - tl - 4, ".app", 4) == 0) {
    exe[dl - tl] = '\0';
    snprintf(path, sizeof path, "%s/Contents/Resources/%s", exe, LCN_TN_FILE_NAME);
  } else
#endif
    snprintf(path, sizeof path, "%s/%s", exe, LCN_TN_FILE_NAME);
  int e = 0;
  FILE *f = tn_open(path, &e);
  return tn_load_file(f, e, path, out, err, errlen);
}
#endif

#ifdef LCN_STUBCHECK_TESTING
int lcn_tn_load_path(const char *path, lcn_tn_list **out, char *err, size_t errlen) {
  int e = 0;
#ifdef _WIN32
  wchar_t w[4096];
  if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 4096) == 0) return -1;
  FILE *f = tn_open(w, &e);
#else
  FILE *f = tn_open(path, &e);
#endif
  return tn_load_file(f, e, path, out, err, errlen);
}

int lcn_tn_parse(const char *bytes, size_t len, lcn_tn_list **out, char *err, size_t errlen) {
  return tn_parse(bytes, len, out, err, errlen);
}
#endif
