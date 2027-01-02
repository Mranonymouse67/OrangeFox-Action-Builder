# OrangeFox builder: smooth UI additions

Bug fixes (wipe, reflash, lock screen, SD card, kernel zips): [fixes/README.md](fixes/README.md). Menu page layout:
`menu_layout/`. Clear a stuck ROM update (experimental): [cancel_snapshots/README.md](cancel_snapshots/README.md). To work on a runner with the OrangeFox source: **Build** with `ssh` ticked (artifact `ssh-command`).

fastboot for flashing another phone over OTG: `fastboot/`.

Experimental. None of the patches added here have been built for Android or run on a phone.
The options below are off by default in the **Build** workflow.

## Status: why it is slow, and what to do

From a `recovery.log` of the build dated 25 Dec (GPU renderer on, none of the patches below):

- The GPU renderer is active.
- Preparing a frame takes about 1-3 ms. Nearly all the time is in `flip()`.
- Typical frames: pattern screen 11 ms, Telegram 23 ms, console 54 ms, Advanced 65 ms, browser 89 ms.
- 90 Hz needs 11.1 ms.

**The patches here do not fix this by themselves.**

| Patch | Effect on this problem |
|---|---|
| `smooth_ui` | Better pacing and flinging. Does not make drawing faster |
| `gpu_overlap` | Little: there is almost no CPU time to overlap. Leave off |
| `quick_panel` | Adds drawing, so do not expect it to be smooth yet |

### Browser

- The engine is built from source by the **Browser** workflow (`browser/engine/`). Without a screen WebKit
  uses a clock fixed at 60 fps; ours runs at 90.
- Pages are drawn at 720x1400 and the GPU scales them up. The zip and the recovery must both come from
  this version: with an older one the browser does not start.
- `ZINK_DEBUG=sync` is off, it stalled the GPU around every draw. If parts of a page flicker or go missing:
  `setprop persist.fox.browser.sync 1`, then reopen the browser.

### Steps

1. **GPU clock: fixed by `gpu_clock/`.** In a log of 31 Dec, 95% of 3693 GPU batches ran at 340 MHz, the
   lowest of six speeds. Drawing one screen takes 7.5 ms there and 3.2 ms at 955 MHz. The only governor
   in this kernel is `msm-adreno-tz`, so the fix raises the lowest allowed speed (`min_pwrlevel`) instead.
   To compare on the phone: `echo 5 > /sys/class/kgsl/kgsl-3d0/min_pwrlevel` is the old behaviour, `0` the new.
2. **Log slow frames.** Build with `gpu_renderer` + `render_timing`, `gpu_overlap` off.
   Visit Advanced, console and browser, then `adb pull /tmp/recovery.log`.
3. **Read the `ofgpu-stats:` lines.**

| If you see | Likely cause | Fix |
|---|---|---|
| Low `clock` on slow frames | GPU stays at a low speed | Check `min_pwrlevel` is 0 (`gpu_clock/`) |
| `uploads` above 0 on every frame of a still or scrolling page | Images are re-created each frame; each upload also breaks the render pass in `worker.cpp` | Keep those images cached; do all uploads before drawing starts |
| Very high `draws` | Too many small draws or much overdraw | Skip hidden backgrounds; batch glyphs |
| `gpu` much lower than `flip()` | The time is in the page commit | Try `smooth_ui`; check the `foxflip:` lines |
| `gpu` high with none of the above | Fill cost or the canvas copy in the worker | Time inside `worker.cpp` (GPU timestamps); draw straight to the display buffer |

4. Fix the cause the log shows, then add `smooth_ui`, and `quick_panel` last.

## Options

| Option | What it does | Needs | Code |
|---|---|---|---|
| `gpu_renderer` | Draws the UI on the Adreno 613 (Vulkan, Turnip). Was already in this repo | | `patches/ofox_gpu/` |
| `smooth_ui` | Non-blocking page flips; time-based list flinging | | `patches/smooth/` |
| `gpu_overlap` | CPU records the next frame while the GPU draws | `gpu_renderer` | `patches/overlap/` |
| `quick_panel` | Pull-down quick settings and notifications | `gpu_renderer` | `patches/shade/` |

## Try them in stages

Keep a known-good recovery image and fastboot access ready.

1. `gpu_renderer` + `render_timing`
2. add `smooth_ui`
3. add `gpu_overlap`
4. add `quick_panel`

At each stage scroll a long list, take a screenshot, and turn the screen off and on.

## Reading /tmp/recovery.log

| Line | Meaning |
|---|---|
| `ofgpu: GPU renderer active` | GPU drawing is on |
| `ofgpu: ... using the CPU renderer` | The worker is unavailable or failed |
| `foxflip: mode refresh N Hz` | Refresh rate of the selected display mode (`smooth_ui`) |
| `foxflip: ... using blocking commits` | Non-blocking flips are not in use |
| `ofgpu: CPU waited N ms per frame for the GPU` | Time the CPU is still held up (`gpu_overlap`) |
| `Render(): .. flip(): ..` | Per-frame time (`render_timing`). `flip()` includes waiting, so it is not all work |

`render_timing` with `gpu_renderer` (and `gpu_overlap` off) also adds `ofgpu-stats:` lines for
GPU batches over 8 ms: time, draws, texture uploads and GPU clock (`patches/gpustats/`).

At 90 Hz a frame has 11.1 ms.

## Pull-down panel

- Swipe down from the top edge to open. Flick up or tap below it to close.
- Brightness slider; tiles for Data, 5G only, Screenshot, Console, Screen off, Reboot.
- Data and 5G need `browser` or `mobile_data`.
- Notifications (last 4): finished or failed operations, and screenshots.
- Screenshots are saved as `/sdcard/Screenshot_<time>.png`.
- To post your own from GUI code: `fox_shade::notify("Title", "Text");` (GUI thread only, inside `gui.cpp`).
- Unchecked: the Reboot tile assumes the theme page is named `reboot`.

## Recent pages

Part of `quick_panel`.

- Swipe up from the bottom edge. Tap a card to go back to that page, tap above the sheet to close.
- Up to six pages, titles only (no thumbnails), kept until reboot.
- It returns to the page, not to your scroll position.
- Disabled while an operation runs, on lock or decrypt pages, and on the browser page.
- Unchecked: lock screens are recognised by page name (`lock`, `pass`, `decrypt`).
  **With a recovery password set, confirm you cannot swipe past it.**

## Tuning

- Fling distance: `kTau` in `patches/smooth/src/fox_motion.hpp` (higher glides further).
- Spring stiffness: `omega` in `patches/shade/src/fox_motion.hpp` (the panel has its own copy of the file).

## Not done yet

- Ripples, toggle animations
- Offscreen layers and a third display buffer

## Host tests

These run on a PC and use stand-ins for the recovery and the display.

```sh
cd patches/smooth && g++ -std=c++17 test/motion_test.cpp -o /tmp/t && /tmp/t
g++ -std=c++17 test/flip_test.cpp -o /tmp/t && /tmp/t
cd ../shade && g++ -std=c++17 -Itest/stub test/shade_test.cpp -o /tmp/t && /tmp/t
cd ../overlap && sh test/run.sh
```
