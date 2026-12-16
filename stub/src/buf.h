/* buf.h: a growable byte buffer with fixed-endian writers, for the emitters. Internal.
 *
 * A failed allocation sets `oom`; every later write is then ignored, and the emitter checks `oom`
 * once at the end. Nothing here depends on the host's byte order. */
#ifndef LCN_VS_BUF_H
#define LCN_VS_BUF_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint8_t *p;
  size_t len;
  size_t cap;
  int oom;
} vs_buf;

void vb_init(vs_buf *b);
void vb_free(vs_buf *b);
void vb_bytes(vs_buf *b, const void *src, size_t n);
void vb_u8(vs_buf *b, uint64_t v);
void vb_u16(vs_buf *b, uint64_t v);
void vb_u32(vs_buf *b, uint64_t v);
void vb_u64(vs_buf *b, uint64_t v);
void vb_be32(vs_buf *b, uint64_t v);
void vb_be64(vs_buf *b, uint64_t v);
/* The string's bytes, without its NUL. */
void vb_str(vs_buf *b, const char *s);
/* The string's bytes and a NUL. */
void vb_strz(vs_buf *b, const char *s);
/* `s` in a field of 16 bytes, padded with NULs (Mach-O segment and section names). */
void vb_fixed16(vs_buf *b, const char *s);
/* Zero bytes until the length is `n` (nothing when it already is). */
void vb_pad_to(vs_buf *b, size_t n);
/* Zero bytes until the length is a multiple of `a`. */
void vb_align(vs_buf *b, size_t a);
void vb_uleb(vs_buf *b, uint64_t v);
/* Overwrites four bytes at `at` (little-endian); `at + 4` must be within the length. */
void vb_put_u32(vs_buf *b, size_t at, uint32_t v);

size_t vs_uleb_len(uint64_t v);
size_t vs_align_up(size_t n, size_t a);

#endif
