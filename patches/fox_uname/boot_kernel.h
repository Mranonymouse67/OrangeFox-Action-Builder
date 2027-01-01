/* The kernel version in a boot image: raw, gzip or LZ4 (legacy) kernel, boot header v0 to v4. */
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#define BANNER "Linux version "
#define KERNEL_MAX (160u << 20)

struct scan { char hold[512]; size_t held; char* out; size_t cap; int found; };

/* Look for the banner in a stream of pieces. The end of each piece is kept for the next one. */
static void scan_feed(struct scan* s, const uint8_t* p, size_t n) {
  while (n && !s->found) {
    size_t take = sizeof(s->hold) - s->held;
    if (take > n) take = n;
    memcpy(s->hold + s->held, p, take);
    s->held += take; p += take; n -= take;
    if (s->held < sizeof(s->hold)) return;
    const size_t tag = sizeof(BANNER) - 1;
    size_t at = 0;
    for (; at + 384 <= s->held; at++) {
      const char* c = s->hold + at;
      if (*c != 'L' || memcmp(c, BANNER, tag) || c[tag] < '0' || c[tag] > '9') continue;
      size_t k = 0;
      while (k + 1 < s->cap && k < 384 && c[k] >= ' ' && c[k] <= '~') { s->out[k] = c[k]; k++; }
      s->out[k] = 0;
      s->found = 1;
      return;
    }
    s->held -= at;
    memmove(s->hold, s->hold + at, s->held);
  }
}
static void scan_end(struct scan* s) {
  static const uint8_t zero[sizeof(s->hold)];
  scan_feed(s, zero, sizeof(zero));
  scan_feed(s, zero, sizeof(zero));
}

/* One LZ4 block. Returns the size of the output, or -1 on damaged input. */
static long lz4_block(const uint8_t* in, size_t n, uint8_t* out, size_t cap) {
  size_t i = 0, o = 0;
  while (i < n) {
    const unsigned token = in[i++];
    size_t len = token >> 4;
    if (len == 15) { unsigned b; do { if (i >= n) return -1; b = in[i++]; len += b; } while (b == 255); }
    if (len > n - i || len > cap - o) return -1;
    memcpy(out + o, in + i, len);
    i += len; o += len;
    if (i == n) return (long)o; /* the last one has literals only */
    if (n - i < 2) return -1;
    const size_t back = in[i] | (size_t)in[i + 1] << 8;
    i += 2;
    len = token & 15;
    if (len == 15) { unsigned b; do { if (i >= n) return -1; b = in[i++]; len += b; } while (b == 255); }
    len += 4;
    if (!back || back > o || len > cap - o) return -1;
    while (len--) { out[o] = out[o - back]; o++; }
  }
  return (long)o;
}

static uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int read_at(int fd, void* to, size_t n, off_t at) {
  size_t got = 0;
  while (got < n) {
    const ssize_t r = pread(fd, (char*)to + got, n - got, at + got);
    if (r <= 0) return -1;
    got += r;
  }
  return 0;
}

/* The whole "Linux version ..." line of the kernel in this boot image. 0 if found. */
static int boot_kernel_banner(const char* path, char* out, size_t cap) {
  uint8_t head[4096];
  struct scan s = {{0}, 0, out, cap, 0};
  out[0] = 0;
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  uint8_t* k = NULL;
  if (read_at(fd, head, sizeof(head), 0) || memcmp(head, "ANDROID!", 8)) goto end;
  const uint32_t size = le32(head + 8), version = le32(head + 40);
  const uint32_t page = version == 3 || version == 4 ? 4096 : le32(head + 36);
  if (size < 64 || size > KERNEL_MAX || page < 2048 || page > 65536) goto end;
  k = malloc(size);
  if (!k || read_at(fd, k, size, page)) goto end;

  if (k[0] == 0x1f && k[1] == 0x8b) {
    z_stream z = {0};
    uint8_t* piece = malloc(1 << 16);
    if (piece && inflateInit2(&z, 31) == Z_OK) {
      z.next_in = k; z.avail_in = size;
      int r;
      do {
        z.next_out = piece; z.avail_out = 1 << 16;
        r = inflate(&z, Z_NO_FLUSH);
        scan_feed(&s, piece, (1 << 16) - z.avail_out);
      } while (r == Z_OK && !s.found);
      inflateEnd(&z);
    }
    free(piece);
  } else if (le32(k) == 0x184c2102) { /* legacy frame: blocks of up to 8 MiB */
    const size_t cap8 = 8u << 20;
    uint8_t* piece = malloc(cap8);
    for (size_t at = 4; piece && at + 4 <= size && !s.found;) {
      const uint32_t n = le32(k + at);
      at += 4;
      if (n == 0x184c2102) continue;
      if (!n || n > size - at) break;
      const long got = lz4_block(k + at, n, piece, cap8);
      if (got < 0) break;
      scan_feed(&s, piece, got);
      at += n;
    }
    free(piece);
  } else {
    scan_feed(&s, k, size);
  }
  if (!s.found) scan_end(&s);
end:
  free(k);
  close(fd);
  return s.found ? 0 : -1;
}
