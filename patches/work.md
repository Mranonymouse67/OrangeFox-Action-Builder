# Smoother browser scrolling

## First
- [ ] Build and check the page draws correctly (fast copy and frame overlap are in, untested)
- [ ] Turn on `render_timing`, scroll for 10 seconds, save `/tmp/recovery.log`

## Then, in order
- [ ] Wake the GUI loop when a new frame arrives, so frames don't wait for the next tick (`loopTimer`, `gui/gui.cpp`)
- [ ] Check the panel really runs at 90 Hz
- [ ] If `flip()` is slow: draw into the back buffer and page flip in step with refresh (`minuitwrp/graphics_drm.cpp`, affects all screens)

## If still not smooth
- [ ] Render at 2x instead of 3x (softer text; rebuild host and worker)
- [ ] Zero-copy: start with `dmabuf_probe show` (stop recovery first)
