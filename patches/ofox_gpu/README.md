# OrangeFox GPU renderer

gr_* calls -> recording GGLContext (recovery) -> shared memory -> ofox-gpu-worker (Turnip)
-> canvas -> DRM buffers -> the existing page flip. GUI code keeps calling gr_* as before.

- On the GPU: fills, lines, image and text blits, blending, scaling of browser frames,
  rounded list groups (shader), text drawn glyph by glyph from cached glyph textures,
  copy to the display buffer.
- Still on the CPU: layout, FreeType rasterising (once per glyph), PNG/SVG decode, one
  texel copy per new image or glyph, and command recording.
- Falls back to pixelflinger if the worker is missing, fails or times out, or if the screen
  is rotated, has overscan, or is not 32-bit.
- Off switch: setprop persist.ofox.gpu 0, then restart recovery.

Needs /dev/kgsl-3d0 and the A613 firmware (your Build.yml adds it when "browser" is on).
Set a 32-bit TARGET_RECOVERY_PIXEL_FORMAT (e.g. RGBX_8888) if the device tree has none.

Tested: apply.py on the clean tree and after the browser patch; recorder against a fake
worker (test/); host syntax check of the recorder and four patched minuitwrp files.
Not tested: worker.cpp and shaders have never been compiled; graphics_drm.cpp and the
Android build; anything on a phone.

First boot: check recovery.log for "ofgpu:". Then compare screens, screenshots, text
colour, line widths and the browser against a CPU build.

## Build job
Built by its own `ofox_gpu` job in Build.yml, on `ubuntu-24.04-arm` (a native
ARM64 runner) rather than inside the main `build` job via QEMU emulation -
same approach as worker/build.sh always assumed. No QEMU setup and no
committed-prebuilt workaround needed; a native build is fast enough on its
own. `build` depends on it (`needs: [ofox_gpu]`) and downloads the
`ofox-gpu` artifact instead of building in place.

## telegram/
Telegram pages for OrangeFox, installed separately: see telegram/ofox/README.md.
recovery-telegram-kit has two small fixes (worker, pack.py); the top install.sh
does not install Telegram.
