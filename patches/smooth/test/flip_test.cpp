// Runs fox_flip.inc against a fake DRM: event pacing and both fallbacks.
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <poll.h>
#include <unistd.h>
struct drmModeAtomicReq {}; typedef drmModeAtomicReq* drmModeAtomicReqPtr;
struct drmEventContext { int version; void* v; void (*page_flip_handler)(int, unsigned, unsigned, unsigned, void*); };
#define DRM_MODE_ATOMIC_NONBLOCK 0x200
#define DRM_MODE_PAGE_FLIP_EVENT 0x01
#define DRM_MODE_ATOMIC_ALLOW_MODESET 0x400
static bool current_blank_state = false;
static int drm_fd, wfd, fail_nonblock, send_event = 1, blocking;
static int drmModeAtomicCommit(int, drmModeAtomicReqPtr, unsigned flags, void*) {
  if (flags & DRM_MODE_ATOMIC_NONBLOCK) {
    if (fail_nonblock) return -EINVAL;
    if (send_event) assert(write(wfd, "x", 1) == 1);
  } else ++blocking;
  return 0;
}
static int drmHandleEvent(int fd, drmEventContext* ev) {
  char c; assert(read(fd, &c, 1) == 1);
  ev->page_flip_handler(fd, 0, 0, 0, nullptr); return 0;
}
#include "../src/fox_flip.inc"
int main() {
  int p[2]; assert(!pipe(p)); drm_fd = p[0]; wfd = p[1];
  drmModeAtomicReq r;
  assert(!fox_flip_commit(&r) && fox_flip_pending);
  fox_flip_wait(); assert(!fox_flip_pending && fox_flip_async);
  send_event = 0;                       // event never arrives
  fox_flip_commit(&r); fox_flip_wait(); assert(!fox_flip_pending && !fox_flip_async);
  fox_flip_commit(&r); assert(blocking == 1);
  fox_flip_async = true; fail_nonblock = 1;  // driver rejects nonblocking
  fox_flip_commit(&r); assert(blocking == 2 && !fox_flip_async);
  fox_flip_async = true; fail_nonblock = 0; current_blank_state = true;  // screen off
  fox_flip_commit(&r); assert(blocking == 3 && fox_flip_async && !fox_flip_pending);
  puts("ok");
}
