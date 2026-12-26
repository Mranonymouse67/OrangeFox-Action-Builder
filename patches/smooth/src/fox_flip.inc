// Vsync-paced page flips. A commit returns at once; the next frame waits for
// the flip to finish before it touches the buffer that was on screen.
static bool fox_flip_pending = false;
static bool fox_flip_async = true;

static void fox_flip_done(int, unsigned, unsigned, unsigned, void*) {
  fox_flip_pending = false;
}

static void fox_flip_wait() {
  while (fox_flip_pending) {
    pollfd p = {drm_fd, POLLIN, 0};
    const int n = poll(&p, 1, 100);
    if (n < 0 && errno == EINTR) continue;
    drmEventContext ev = {};
    ev.version = 2;
    ev.page_flip_handler = fox_flip_done;
    if (n <= 0 || drmHandleEvent(drm_fd, &ev)) {
      printf("foxflip: no flip event, using blocking commits\n");
      fox_flip_pending = false;
      fox_flip_async = false;
    }
  }
}

static int fox_flip_commit(drmModeAtomicReqPtr req) {
  // a blanked CRTC cannot send flip events; that is not a reason to give up on them
  if (fox_flip_async && !current_blank_state) {
    const int ret = drmModeAtomicCommit(
        drm_fd, req, DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT, NULL);
    if (!ret) {
      fox_flip_pending = true;
      return 0;
    }
    printf("foxflip: nonblocking commit failed (%d), using blocking commits\n", ret);
    if (ret != -EBUSY) fox_flip_async = false;
  }
  return drmModeAtomicCommit(drm_fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);
}

