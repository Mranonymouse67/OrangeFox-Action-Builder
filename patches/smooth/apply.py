#!/usr/bin/env python3
"""Smooth UI engine. usage: apply.py <bootable/recovery>
Run AFTER the browser and GPU renderer patches. Writes nothing unless every anchor matches."""
import re, shutil, sys
from pathlib import Path

here = Path(__file__).resolve().parent
rec = Path(sys.argv[1]).resolve()
files = {}

def load(p):
    if p not in files:
        files[p] = (rec / p).read_text()
    return files[p]

def edit(p, anchor, new, where="after", count=1):
    s = load(p)
    m = list(re.finditer(anchor, s, re.M))
    if len(m) != count:
        sys.exit(f"::error::{p}: expected {count} match(es) for {anchor!r}, found {len(m)}")
    for x in reversed(m):
        a, b = x.span()
        if where == "replace":
            s = s[:a] + new + s[b:]
        else:
            cut = b if where == "after" else a
            s = s[:cut] + new + s[cut:]
    files[p] = s

D = "minuitwrp/graphics_drm.cpp"
S = "gui/scrolllist.cpp"
if "fox_flip_wait" in load(D):
    sys.exit("already applied")

# --- page flips ---
edit(D, r'^static void drm_blank\([^)]*\) \{\n', (here / "src/fox_flip.inc").read_text(), "before")
edit(D, r'ret = drmModeAtomicCommit\(drm_fd, atomic_req,\s*DRM_MODE_ATOMIC_ALLOW_MODESET, NULL\);(?=\s*drmModeAtomicFree\(atomic_req\);\s*if \(ret\)\s*printf\("Atomic commit failed)',
     'ret = fox_flip_commit(atomic_req);', "replace")
# CPU path: do not write into a buffer that is still on screen
edit(D, r'(?=^\s*memcpy\(drm_surfaces\[current_buffer\]->base\.data,)', '    fox_flip_wait();\n')
# GPU path: the worker writes into the buffer this returns
if "int drm_gpu_back_buffer()" in load(D):
    edit(D, r'^int drm_gpu_back_buffer\(\) \{\n', '    fox_flip_wait();\n')
# blank/unblank must not race a pending flip
edit(D, r'^static void drm_blank\([^)]*\) \{\n', '  fox_flip_wait();\n')
edit(D, r'(?=^\s*drm_blank\(nullptr, true\);)', '    fox_flip_wait();\n')
edit(D, r'^\s*printf\("width: %d, height: %d\\n", width, height\);\n',
     '  printf("foxflip: mode refresh %u Hz\\n", main_monitor_crtc->mode.vrefresh);\n')

# --- frame loop: tick slightly early and let the flip wait set the pace ---
edit("gui/gui.cpp", r'\(1\.0 / TW_FRAMERATE \* 1000000000\)', '((1.0 / TW_FRAMERATE - 0.002) * 1000000000)', "replace")

# --- scrolling ---
edit(S, r'^#include "objects\.hpp"\n', '''#include "fox_motion.hpp"
#include <map>

// per-list state, kept here so objects.hpp is untouched
static std::map<const void*, foxmotion::Fling> fox_flings;
''')
edit(S, r'^\tfirstDisplayedItem = mItemSpacing = [^\n]*\n', '\tfox_flings.erase(this);  // the address may be reused\n')
# the old per-frame constants are unused now
edit(S, r'^const float SCROLLING_SPEED_DECREMENT[^\n]*\nconst int SCROLLING_FLOOR[^\n]*\n', '', "replace")
# replace the per-frame friction block
edit(S, r'^\t// Handle kinetic scrolling\n(?:.*\n)*?\tif \(abs\(scrollingSpeed\) < SCROLLING_FLOOR\)\n\t\tscrollingSpeed = 0;\n',
     '''\t// Handle kinetic scrolling (time based)
\tif (scrollingSpeed == 0)
\t\treturn 0;  // other code sets this to 0 to stop a fling
\t{
\t\tfoxmotion::Fling& fling = fox_flings[this];
\t\tconst int limit = std::max(actualItemHeight * std::max(3, GetDisplayItemCount()), 1);
\t\ty_offset += std::max(-limit, std::min(limit, fling.step(foxmotion::now())));
\t\tif (!fling.active())
\t\t\tscrollingSpeed = 0;
\t}
''', "replace")
edit(S, r'^\t\tlastY = last2Y = y;\n', '\t\tfox_flings[this].reset();\n\t\tfox_flings[this].sample(foxmotion::now(), y);\n')
edit(S, r'^\t\t\tlastY = y; // update last touch[^\n]*\n', '\t\t\tfox_flings[this].sample(foxmotion::now(), y);\n')
edit(S, r'^\t\t\tscrollingSpeed = lastY - last2Y;\n\t\t\tif \(abs\(scrollingSpeed\) < touchDebounce\)\n\t\t\t\tscrollingSpeed = 0;\n',
     '\t\t\tscrollingSpeed = fox_flings[this].start(foxmotion::now()) ? 1 : 0;\n\t\t\tmUpdate = 1;\n', "replace")

for p, s in files.items():
    (rec / p).write_text(s)
shutil.copy(here / "src/fox_motion.hpp", rec / "gui/fox_motion.hpp")
print(f"foxsmooth: patched {len(files)} files")
