// xz-embedded's API on top of liblzma, for the PC test only.
#pragma once
#include <lzma.h>
#include <stddef.h>
#include <stdint.h>
struct xz_buf { const uint8_t* in; size_t in_pos, in_size; uint8_t* out; size_t out_pos, out_size; };
enum xz_ret { XZ_OK, XZ_STREAM_END, XZ_FAIL };
#define XZ_DYNALLOC 2
struct xz_dec { lzma_stream s; };
static inline void xz_crc32_init() {}
static inline xz_dec* xz_dec_init(int, uint32_t) {
  xz_dec* d = new xz_dec{LZMA_STREAM_INIT};
  if (lzma_stream_decoder(&d->s, 128u << 20, 0) != LZMA_OK) { delete d; return nullptr; }
  return d;
}
static inline void xz_dec_end(xz_dec* d) { lzma_end(&d->s); delete d; }
static inline xz_ret xz_dec_run(xz_dec* d, xz_buf* b) {
  d->s.next_in = b->in + b->in_pos; d->s.avail_in = b->in_size - b->in_pos;
  d->s.next_out = b->out + b->out_pos; d->s.avail_out = b->out_size - b->out_pos;
  const lzma_ret r = lzma_code(&d->s, LZMA_RUN);
  b->in_pos = b->in_size - d->s.avail_in; b->out_pos = b->out_size - d->s.avail_out;
  return r == LZMA_STREAM_END ? XZ_STREAM_END : r == LZMA_OK ? XZ_OK : XZ_FAIL;
}
