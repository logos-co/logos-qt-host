/* lcn-viewstub: the emitter's command, for the view kit and for tests [G1143].
 *
 *   lcn-viewstub emit   --format 1 --platform <p> <module> -o <file>
 *   lcn-viewstub digest --format 1 --platform <p> <module>
 *   lcn-viewstub platforms
 *
 * `emit` never writes into an existing file, and creates the output read-only. `digest` prints
 * the stub's BLAKE3-256 in lowercase hex. */
#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L /* O_CLOEXEC */
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "lcn/viewstub.h"

static int usage(void) {
  fprintf(stderr, "usage: lcn-viewstub emit --format 1 --platform <p> <module> -o <file>\n"
                  "       lcn-viewstub digest --format 1 --platform <p> <module>\n"
                  "       lcn-viewstub platforms\n");
  return 2;
}

static int write_new_read_only(const char *path, const uint8_t *p, size_t n) {
#ifdef _WIN32
  int fd = _open(path, _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD);
#else
  int fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0444);
#endif
  if (fd < 0) {
    fprintf(stderr, "lcn-viewstub: %s: %s\n", path, strerror(errno));
    return -1;
  }
  size_t done = 0;
  while (done < n) {
#ifdef _WIN32
    int w = _write(fd, p + done, (unsigned)(n - done));
#else
    ssize_t w = write(fd, p + done, n - done);
#endif
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      fprintf(stderr, "lcn-viewstub: %s: write failed\n", path);
#ifdef _WIN32
      _close(fd);
      _unlink(path);
#else
      close(fd);
      unlink(path);
#endif
      return -1;
    }
    done += (size_t)w;
  }
#ifdef _WIN32
  if (_close(fd) != 0) return -1;
#else
  if (close(fd) != 0) return -1;
#endif
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 2) return usage();
  const char *cmd = argv[1];
  if (strcmp(cmd, "platforms") == 0) {
    for (int p = 1; p <= 4; p++) printf("%s\n", lcn_vs_platform_name((lcn_vs_platform)p));
    return 0;
  }
  if (strcmp(cmd, "emit") != 0 && strcmp(cmd, "digest") != 0) return usage();
  const char *format = NULL, *platform = NULL, *module = NULL, *out = NULL;
  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--format") == 0 && i + 1 < argc)
      format = argv[++i];
    else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc)
      platform = argv[++i];
    else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
      out = argv[++i];
    else if (argv[i][0] != '-' && module == NULL)
      module = argv[i];
    else
      return usage();
  }
  if (format == NULL || platform == NULL || module == NULL) return usage();
  if (strcmp(format, "1") != 0) {
    fprintf(stderr, "lcn-viewstub: stub format %s is not one this emitter writes (it writes format 1)\n",
            format);
    return 1;
  }
  lcn_vs_platform p = lcn_vs_platform_from_name(platform);
  if (p == 0) {
    fprintf(stderr, "lcn-viewstub: unknown platform %s (see `lcn-viewstub platforms`)\n", platform);
    return 1;
  }
  char err[256];
  if (strcmp(cmd, "digest") == 0) {
    if (out != NULL) return usage();
    uint8_t d[32];
    if (lcn_vs_digest(module, LCN_VS_FORMAT_1, p, d, err, sizeof err) != 0) {
      fprintf(stderr, "lcn-viewstub: %s\n", err);
      return 1;
    }
    for (int i = 0; i < 32; i++) printf("%02x", d[i]);
    printf("\n");
    return 0;
  }
  if (out == NULL) return usage();
  static uint8_t stub[LCN_VS_MAX_SIZE];
  size_t len = 0;
  int rc = lcn_vs_emit(module, LCN_VS_FORMAT_1, p, stub, sizeof stub, &len, err, sizeof err);
  if (rc != 0) {
    fprintf(stderr, "lcn-viewstub: %s\n", rc > 0 ? "the stub is larger than LCN_VS_MAX_SIZE" : err);
    return 1;
  }
  return write_new_read_only(out, stub, len) == 0 ? 0 : 1;
}
