// Stage 1 of zero-copy: can the display scan out a dma-heap buffer?
// Usage: dmabuf_probe          import test only
//        dmabuf_probe show     also put colour bars on screen (stop recovery first)
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static void check(int result, const char *step) {
  if (result < 0) { printf("FAIL %s: %s\n", step, strerror(errno)); exit(1); }
  printf("ok   %s\n", step);
}

int main(int argc, char **argv) {
  int card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
  check(card, "open card0");

  uint32_t crtcs[16], connectors[16];
  struct drm_mode_card_res res = {0};
  check(ioctl(card, DRM_IOCTL_MODE_GETRESOURCES, &res), "count resources");
  if (res.count_crtcs > 16 || res.count_connectors > 16) return puts("FAIL too many resources"), 1;
  res.count_fbs = res.count_encoders = 0;
  res.crtc_id_ptr = (uintptr_t)crtcs;
  res.connector_id_ptr = (uintptr_t)connectors;
  check(ioctl(card, DRM_IOCTL_MODE_GETRESOURCES, &res), "read resources");

  struct drm_mode_modeinfo mode = {0};
  uint32_t connector = 0;
  for (uint32_t i = 0; i < res.count_connectors && !connector; i++) {
    struct drm_mode_get_connector c = {.connector_id = connectors[i]};
    if (ioctl(card, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes) continue;
    struct drm_mode_modeinfo *modes = calloc(c.count_modes, sizeof(*modes));
    c.count_props = c.count_encoders = 0;
    c.modes_ptr = (uintptr_t)modes;
    if (!ioctl(card, DRM_IOCTL_MODE_GETCONNECTOR, &c)) { mode = modes[0]; connector = connectors[i]; }
    free(modes);
  }
  if (!connector || !res.count_crtcs) return puts("FAIL no connected screen"), 1;
  printf("screen %ux%u @ %u Hz\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);

  const uint32_t pitch = (mode.hdisplay * 4 + 127) & ~127u;
  const size_t size = (size_t)pitch * mode.vdisplay;
  int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
  check(heap, "open dma_heap/system");
  struct dma_heap_allocation_data alloc = {.len = size, .fd_flags = O_RDWR | O_CLOEXEC};
  check(ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &alloc), "allocate buffer");

  uint8_t *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, alloc.fd, 0);
  check(map == MAP_FAILED ? -1 : 0, "map buffer");
  struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
  check(ioctl(alloc.fd, DMA_BUF_IOCTL_SYNC, &sync), "begin write");
  const uint32_t bars[4] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};  // R G B white
  for (uint32_t y = 0; y < mode.vdisplay; y++) {
    uint32_t *row = (uint32_t *)(map + (size_t)y * pitch);
    for (uint32_t x = 0; x < mode.hdisplay; x++) row[x] = bars[x * 4 / mode.hdisplay];
  }
  sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
  check(ioctl(alloc.fd, DMA_BUF_IOCTL_SYNC, &sync), "end write");

  struct drm_prime_handle prime = {.fd = (int)alloc.fd};
  check(ioctl(card, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime), "import into display driver");
  struct drm_mode_fb_cmd2 fb = {.width = mode.hdisplay, .height = mode.vdisplay,
                                .pixel_format = DRM_FORMAT_XBGR8888};
  fb.handles[0] = prime.handle;
  fb.pitches[0] = pitch;
  check(ioctl(card, DRM_IOCTL_MODE_ADDFB2, &fb), "create framebuffer");

  if (argc > 1 && !strcmp(argv[1], "show")) {
    struct drm_mode_crtc crtc = {.crtc_id = crtcs[0], .fb_id = fb.fb_id, .mode_valid = 1,
                                 .mode = mode, .count_connectors = 1,
                                 .set_connectors_ptr = (uintptr_t)&connector};
    check(ioctl(card, DRM_IOCTL_MODE_SETCRTC, &crtc), "show on screen");
    puts("Look for red, green, blue and white bars (10 seconds).");
    sleep(10);
  }
  puts("PASS");
  return 0;
}
