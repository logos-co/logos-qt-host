#include "buf.h"

#include <stdlib.h>
#include <string.h>

void vb_init(vs_buf *b) {
  b->p = NULL;
  b->len = 0;
  b->cap = 0;
  b->oom = 0;
}

void vb_free(vs_buf *b) {
  free(b->p);
  vb_init(b);
}

static int vb_reserve(vs_buf *b, size_t extra) {
  if (b->oom) return 0;
  if (extra > SIZE_MAX - b->len) {
    b->oom = 1;
    return 0;
  }
  size_t need = b->len + extra;
  if (need <= b->cap) return 1;
  size_t cap = b->cap ? b->cap : 4096;
  while (cap < need) {
    if (cap > SIZE_MAX / 2) {
      cap = need;
      break;
    }
    cap *= 2;
  }
  uint8_t *p = realloc(b->p, cap);
  if (p == NULL) {
    b->oom = 1;
    return 0;
  }
  b->p = p;
  b->cap = cap;
  return 1;
}

void vb_bytes(vs_buf *b, const void *src, size_t n) {
  if (n == 0 || !vb_reserve(b, n)) return;
  memcpy(b->p + b->len, src, n);
  b->len += n;
}

static void vb_le(vs_buf *b, uint64_t v, int n) {
  if (!vb_reserve(b, (size_t)n)) return;
  for (int i = 0; i < n; i++) b->p[b->len++] = (uint8_t)((v >> (8 * i)) & 0xff);
}

static void vb_be(vs_buf *b, uint64_t v, int n) {
  if (!vb_reserve(b, (size_t)n)) return;
  for (int i = n - 1; i >= 0; i--) b->p[b->len++] = (uint8_t)((v >> (8 * i)) & 0xff);
}

void vb_u8(vs_buf *b, uint64_t v) { vb_le(b, v, 1); }
void vb_u16(vs_buf *b, uint64_t v) { vb_le(b, v, 2); }
void vb_u32(vs_buf *b, uint64_t v) { vb_le(b, v, 4); }
void vb_u64(vs_buf *b, uint64_t v) { vb_le(b, v, 8); }
void vb_be32(vs_buf *b, uint64_t v) { vb_be(b, v, 4); }
void vb_be64(vs_buf *b, uint64_t v) { vb_be(b, v, 8); }

void vb_str(vs_buf *b, const char *s) { vb_bytes(b, s, strlen(s)); }

void vb_strz(vs_buf *b, const char *s) { vb_bytes(b, s, strlen(s) + 1); }

void vb_fixed16(vs_buf *b, const char *s) {
  size_t n = strlen(s);
  for (size_t i = 0; i < 16; i++) vb_u8(b, i < n ? (uint8_t)s[i] : 0);
}

void vb_pad_to(vs_buf *b, size_t n) {
  if (b->len >= n) return;
  if (!vb_reserve(b, n - b->len)) return;
  memset(b->p + b->len, 0, n - b->len);
  b->len = n;
}

void vb_align(vs_buf *b, size_t a) { vb_pad_to(b, vs_align_up(b->len, a)); }

void vb_uleb(vs_buf *b, uint64_t v) {
  do {
    uint8_t c = (uint8_t)(v & 0x7f);
    v >>= 7;
    if (v != 0) c |= 0x80;
    vb_u8(b, c);
  } while (v != 0);
}

void vb_put_u32(vs_buf *b, size_t at, uint32_t v) {
  if (b->oom || at > b->len || b->len - at < 4) {
    b->oom = 1;
    return;
  }
  for (int i = 0; i < 4; i++) b->p[at + (size_t)i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

size_t vs_uleb_len(uint64_t v) {
  size_t n = 1;
  while (v >= 0x80) {
    v >>= 7;
    n++;
  }
  return n;
}

size_t vs_align_up(size_t n, size_t a) { return (n + a - 1) / a * a; }
