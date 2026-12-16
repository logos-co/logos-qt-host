/* vs-hash sha256|blake3 FILE: the emitter's own SHA-256 or BLAKE3-256 of a file, in lowercase hex,
 * for the comparison with coreutils' sha256sum and b3sum (nix/checks.nix). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emit.h"
#include "sha256.h"

int main(int argc, char **argv) {
  if (argc != 3 || (strcmp(argv[1], "sha256") != 0 && strcmp(argv[1], "blake3") != 0)) {
    fprintf(stderr, "usage: vs-hash sha256|blake3 FILE\n");
    return 2;
  }
  FILE *f = fopen(argv[2], "rb");
  if (f == NULL) {
    perror(argv[2]);
    return 1;
  }
  size_t cap = 1 << 16, n = 0;
  uint8_t *p = malloc(cap);
  for (;;) {
    if (p == NULL) return 1;
    size_t r = fread(p + n, 1, cap - n, f);
    n += r;
    if (n < cap) break;
    cap *= 2;
    p = realloc(p, cap);
  }
  if (ferror(f)) return 1;
  fclose(f);
  uint8_t d[32];
  if (argv[1][0] == 's')
    vs_sha256(p, n, d);
  else
    vs_blake3(p, n, d);
  for (int i = 0; i < 32; i++) printf("%02x", d[i]);
  printf("\n");
  free(p);
  return 0;
}
