#!/usr/bin/env python3
"""Zero-copy step 1: show a dma-heap buffer from inside recovery.
Usage: apply.py <bootable/recovery>. Trigger on the phone: touch /tmp/zc_test"""
import pathlib
import sys

CODE = r'''// zc_test: temporary zero-copy screen test
struct zc_heap_alloc { uint64_t len; uint32_t fd; uint32_t fd_flags; uint64_t heap_flags; };
#define ZC_HEAP_ALLOC _IOWR('H', 0, struct zc_heap_alloc)

static void zc_test() {
  const uint32_t w = main_monitor_crtc->mode.hdisplay;
  const uint32_t h = main_monitor_crtc->mode.vdisplay;
  const uint32_t pitch = (w * 4 + 127) & ~127u;
  const size_t size = (size_t)pitch * h;
  uint32_t handle = 0, fb = 0;
  uint32_t handles[4] = {}, pitches[4] = {}, offsets[4] = {};
  const uint32_t bars[4] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};  // R G B white
  uint8_t* map = nullptr;
  drmModeAtomicReqPtr req = nullptr;

  struct zc_heap_alloc alloc = {};
  alloc.len = size;
  alloc.fd_flags = O_RDWR | O_CLOEXEC;
  int buf = -1;
  int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
  if (heap < 0 || ioctl(heap, ZC_HEAP_ALLOC, &alloc)) { printf("zc_test: alloc failed: %s\n", strerror(errno)); goto out; }
  buf = alloc.fd;

  map = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, buf, 0));
  if (map == MAP_FAILED) { map = nullptr; printf("zc_test: mmap failed\n"); goto out; }
  {
    struct dma_buf_sync sync = {DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
    ioctl(buf, DMA_BUF_IOCTL_SYNC, &sync);
    for (uint32_t y = 0; y < h; y++) {
      uint32_t* row = reinterpret_cast<uint32_t*>(map + (size_t)y * pitch);
      for (uint32_t x = 0; x < w; x++) row[x] = bars[x * 4 / w];
    }
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
    ioctl(buf, DMA_BUF_IOCTL_SYNC, &sync);
  }

  if (drmPrimeFDToHandle(drm_fd, buf, &handle)) { printf("zc_test: import failed\n"); goto out; }
  handles[0] = handle;
  pitches[0] = pitch;
  if (drmModeAddFB2(drm_fd, w, h, DRM_FORMAT_XBGR8888, handles, pitches, offsets, &fb, 0)) {
    printf("zc_test: AddFB2 failed\n");
    goto out;
  }

  req = drmModeAtomicAlloc();
  if (!req) goto out;
  for (uint32_t i = 0; i < number_of_lms; i++)
    drmModeAtomicAddProperty(req, plane_res[i].plane->plane_id, fb_prop_id, fb);
  if (drmModeAtomicCommit(drm_fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr)) {
    printf("zc_test: commit failed: %s\n", strerror(errno));
    goto out;
  }
  printf("zc_test: showing bars\n");
  sleep(5);
  update_plane_fb();  // back to the normal buffer
  printf("zc_test: done\n");

out:
  if (req) drmModeAtomicFree(req);
  if (fb) drmModeRmFB(drm_fd, fb);
  if (handle) {
    struct drm_gem_close gem = {};
    gem.handle = handle;
    drmIoctl(drm_fd, DRM_IOCTL_GEM_CLOSE, &gem);
  }
  if (map) munmap(map, size);
  if (buf >= 0) close(buf);
  if (heap >= 0) close(heap);
}

'''

path = pathlib.Path(sys.argv[1]) / "minuitwrp/graphics_drm.cpp"
text = path.read_text()

def insert(anchor, new, after=False):
    global text
    if text.count(anchor) != 1:
        sys.exit(f"zerocopy_test: anchor not found exactly once: {anchor!r}")
    text = text.replace(anchor, anchor + new if after else new + anchor)

insert("#include <sys/mman.h>\n", "#include <sys/ioctl.h>\n#include <linux/dma-buf.h>\n", after=True)
insert("static GRSurface* drm_flip(", CODE)
insert("    update_plane_fb();\n    current_buffer = 1 - current_buffer;\n",
       '    if (unlink("/tmp/zc_test") == 0) { update_plane_fb(); zc_test(); }\n')
path.write_text(text)
print("zerocopy_test: applied")
