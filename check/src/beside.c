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
#include <fcntl.h>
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
FILE *tn_open_max(const wchar_t *path, size_t max_bytes, int *open_errno) {
  /* [P6-C2] Open without following NTFS symlinks/junctions so a reparse point at the trust-file
   * path is always refused as TN_NOT_REGULAR rather than silently followed. */
  HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
  if (h == INVALID_HANDLE_VALUE) {
    DWORD e = GetLastError();
    if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
      *open_errno = ENOENT;
    else if (e == ERROR_ACCESS_DENIED)
      *open_errno = EACCES;
    else
      *open_errno = EIO;
    return NULL;
  }
  if (GetFileType(h) != FILE_TYPE_DISK) {
    CloseHandle(h);
    *open_errno = TN_NOT_REGULAR;
    return NULL;
  }
  FILE_BASIC_INFO binfo;
  if (!GetFileInformationByHandleEx(h, FileBasicInfo, &binfo, sizeof binfo) ||
      (binfo.FileAttributes &
       (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0) {
    CloseHandle(h);
    *open_errno = TN_NOT_REGULAR;
    return NULL;
  }
  LARGE_INTEGER fsize;
  if (!GetFileSizeEx(h, &fsize) || fsize.QuadPart < 0 ||
      (unsigned long long)fsize.QuadPart > (unsigned long long)max_bytes) {
    CloseHandle(h);
    *open_errno = TN_NOT_REGULAR;
    return NULL;
  }
  int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
  if (fd < 0) {
    CloseHandle(h);
    *open_errno = errno != 0 ? errno : EIO;
    return NULL;
  }
  FILE *f = _fdopen(fd, "rb");
  if (f == NULL) {
    *open_errno = errno != 0 ? errno : EIO;
    _close(fd);
    return NULL;
  }
  return f;
}
#else
FILE *tn_open_max(const char *path, size_t max_bytes, int *open_errno) {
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
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (off_t)max_bytes) {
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
static int beside_program_path_w(const wchar_t *name, wchar_t path[32768], const char *label, char *err,
                                 size_t errlen) {
  DWORD n = GetModuleFileNameW(NULL, path, 32768);
  if (n == 0 || n >= 32768) {
    tn_err(err, errlen, "%s: the program's path is unknown", label);
    return -1;
  }
  wchar_t *slash = wcsrchr(path, L'\\');
  if (slash == NULL || (size_t)(slash + 1 - path) + wcslen(name) + 1 > 32768) {
    tn_err(err, errlen, "%s: the program's folder is unknown", label);
    return -1;
  }
  wcscpy(slash + 1, name);
  return 0;
}

int lcn_tn_load_beside_program(lcn_tn_list **out, char *err, size_t errlen) {
  *out = NULL;
  wchar_t path[32768];
  if (beside_program_path_w(L"" LCN_TN_FILE_NAME, path, "trusted-native list", err, errlen) != 0) return -1;
  int e = 0;
  FILE *f = tn_open_max(path, LCN_TN_MAX_BYTES, &e);
  return tn_load_file(f, e, "beside the program", out, err, errlen);
}

int lcn_em_load_beside_program(char *module_out, size_t module_cap, char *err, size_t errlen) {
  if (module_out != NULL && module_cap > 0) module_out[0] = '\0';
  wchar_t path[32768];
  if (beside_program_path_w(L"" LCN_EM_FILE_NAME, path, "embedder-module", err, errlen) != 0) return -1;
  int e = 0;
  FILE *f = tn_open_max(path, LCN_EM_MAX_BYTES, &e);
  return em_load_file(f, e, "beside the program", module_out, module_cap, err, errlen);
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

static int beside_program_path(const char *filename, char out[PATH_MAX + 64], const char *label, char *err,
                               size_t errlen) {
  char exe[PATH_MAX];
  if (program_path(exe) != 0) {
    tn_err(err, errlen, "%s: the program's path is unknown", label);
    return -1;
  }
  char *slash = strrchr(exe, '/');
  if (slash == NULL) {
    tn_err(err, errlen, "%s: the program's folder is unknown", label);
    return -1;
  }
  *slash = '\0'; /* exe is now the program's folder */
#if defined(__APPLE__)
  /* X.app/Contents/MacOS/<program>: the file is X.app/Contents/Resources/<filename>. */
  size_t dl = strlen(exe);
  const char tail[] = "/Contents/MacOS";
  size_t tl = sizeof tail - 1;
  if (dl > tl && strcmp(exe + dl - tl, tail) == 0 && dl - tl >= 4 &&
      strncmp(exe + dl - tl - 4, ".app", 4) == 0) {
    exe[dl - tl] = '\0';
    snprintf(out, PATH_MAX + 64, "%s/Contents/Resources/%s", exe, filename);
  } else
#endif
    snprintf(out, PATH_MAX + 64, "%s/%s", exe, filename);
  return 0;
}

int lcn_tn_load_beside_program(lcn_tn_list **out, char *err, size_t errlen) {
  *out = NULL;
  char path[PATH_MAX + 64];
  if (beside_program_path(LCN_TN_FILE_NAME, path, "trusted-native list", err, errlen) != 0) return -1;
  int e = 0;
  FILE *f = tn_open_max(path, LCN_TN_MAX_BYTES, &e);
  return tn_load_file(f, e, path, out, err, errlen);
}

int lcn_em_load_beside_program(char *module_out, size_t module_cap, char *err, size_t errlen) {
  if (module_out != NULL && module_cap > 0) module_out[0] = '\0';
  char path[PATH_MAX + 64];
  if (beside_program_path(LCN_EM_FILE_NAME, path, "embedder-module", err, errlen) != 0) return -1;
  int e = 0;
  FILE *f = tn_open_max(path, LCN_EM_MAX_BYTES, &e);
  return em_load_file(f, e, path, module_out, module_cap, err, errlen);
}
#endif

#ifdef LCN_STUBCHECK_TESTING
int lcn_tn_load_path(const char *path, lcn_tn_list **out, char *err, size_t errlen) {
  int e = 0;
#ifdef _WIN32
  wchar_t w[4096];
  if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 4096) == 0) return -1;
  FILE *f = tn_open_max(w, LCN_TN_MAX_BYTES, &e);
#else
  FILE *f = tn_open_max(path, LCN_TN_MAX_BYTES, &e);
#endif
  return tn_load_file(f, e, path, out, err, errlen);
}

int lcn_tn_parse(const char *bytes, size_t len, lcn_tn_list **out, char *err, size_t errlen) {
  return tn_parse(bytes, len, out, err, errlen);
}

int lcn_em_load_path(const char *path, char *module_out, size_t module_cap, char *err, size_t errlen) {
  int e = 0;
#ifdef _WIN32
  wchar_t w[4096];
  if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 4096) == 0) return -1;
  FILE *f = tn_open_max(w, LCN_EM_MAX_BYTES, &e);
#else
  FILE *f = tn_open_max(path, LCN_EM_MAX_BYTES, &e);
#endif
  return em_load_file(f, e, path, module_out, module_cap, err, errlen);
}

int lcn_em_parse(const char *bytes, size_t len, char *module_out, size_t module_cap, char *err,
                 size_t errlen) {
  return em_parse(bytes, len, module_out, module_cap, err, errlen);
}
#endif
