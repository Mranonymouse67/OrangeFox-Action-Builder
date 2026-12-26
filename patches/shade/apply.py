#!/usr/bin/env python3
"""Pull-down panel. usage: apply.py <bootable/recovery>
Needs the GPU renderer patch first. Writes nothing unless every anchor matches."""
import re, shutil, sys
from pathlib import Path

here = Path(__file__).resolve().parent
rec = Path(sys.argv[1]).resolve()
gui = rec / "gui/gui.cpp"
s = gui.read_text()
if "fox_shade" in s:
    sys.exit("already applied")
if "gr_gpu_round_rect" not in (rec / "minuitwrp/include/minuitwrp/minui.h").read_text():
    sys.exit("::error::the pull-down panel needs gpu_renderer ticked")

def once(anchor, new, where):
    global s
    m = list(re.finditer(anchor, s, re.M))
    if len(m) != 1:
        sys.exit(f"::error::gui.cpp: expected one match for {anchor!r}, found {len(m)}")
    a, b = m[0].span()
    cut = a if where == "before" else b
    s = s[:cut] + new + s[cut:]

head, anchor, tail = s.partition("static void flip(void)\n{\n")
if not anchor:
    sys.exit("::error::gui.cpp: flip() not found")
tail, n = re.subn(r'PageManager::NotifyTouch\(', 'fox_shade::touch(', tail)
if n < 3:
    sys.exit(f"::error::gui.cpp: found only {n} touch calls")
s = head + '#include "fox_shade.inc"\n\n' + anchor + "\tfox_shade::draw();\n" + tail

once(r'^\t\tif \(!gForceRender\.get_value\(\)\)\n', "\t\tif (fox_shade::tick())\n\t\t\tgForceRender.set_value(1);\n\n", "before")
# a partial page update would paint over the panel: redraw everything while it shows
once(r'^\t\t\tint ret = PageManager::Update\(\);\n', "\t\t\tif (ret > 0 && fox_shade::visible())\n\t\t\t\tret = 2;\n", "after")

gui.write_text(s)
for name in ("fox_shade.inc", "fox_motion.hpp"):
    shutil.copy(here / "src" / name, rec / "gui" / name)
print(f"foxshade: patched gui.cpp ({n} touch calls)")
