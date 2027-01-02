#!/usr/bin/env python3
"""Slide between pages. usage: apply.py <bootable/recovery>
Needs the GPU renderer patch first. Writes nothing unless every anchor matches."""
import re, shutil, sys
from pathlib import Path

here = Path(__file__).resolve().parent
rec = Path(sys.argv[1]).resolve()
G, C, H = rec / "gui/gui.cpp", rec / "minuitwrp/graphics.cpp", rec / "minuitwrp/include/minuitwrp/minui.h"
gui, gfx, minui = G.read_text(), C.read_text(), H.read_text()
if "fox_present" in gui:
    sys.exit("already applied")

def one(text, old, new, name):
    if text.count(old) != 1:
        sys.exit(f"::error::{name}: expected one {old!r}, found {text.count(old)}")
    return text.replace(old, new)

gfx = one(gfx, "void gr_gpu_sync()\n{", """bool gr_gpu_slide(int offset, bool grab)
{
    if (!gr_gpu)
        return false;
    if (!ofgpu_present_slide(drm_gpu_back_buffer(), offset, grab)) {
        gr_gpu_fallback();
        return false;
    }
    drm_gpu_present();
    return true;
}

void gr_gpu_sync()
{""", "graphics.cpp")
minui = one(minui, "bool gr_gpu_active();\n", "bool gr_gpu_active();\nbool gr_gpu_slide(int offset, bool grab);   // one frame of a page slide\n", "minui.h")

head, anchor, tail = gui.partition("static void flip(void)\n{\n")
body, end, rest = tail.partition("\n}\n")
if not anchor or not end or body.count("gr_flip();") < 1:
    sys.exit("::error::gui.cpp: flip() with gr_flip() not found")
body = body.replace("gr_flip();", "fox_present();")
func = """#include "fox_motion.hpp"
#include <algorithm>
#include <string>
#include <vector>

// Called in place of gr_flip(): slides when the page changed.
static void fox_present()
{
	static std::string last;
	static std::vector<std::string> trail;  // the pages that led here
	const std::string page = PageManager::GetCurrentPage();
	if (page != last && !last.empty() && last != "splash" && gr_gpu_active()) {
		const auto seen = std::find(trail.begin(), trail.end(), page);
		const int direction = page == "main" || seen != trail.end() ? -1 : 1;
		if (direction < 0)
			trail.erase(seen, trail.end());
		else
			trail.push_back(last);
		if (trail.size() > 32)
			trail.erase(trail.begin());
		const double start = foxmotion::now();
		bool grab = true;
		for (;;) {
			const double left = 1.0 - (foxmotion::now() - start) / 0.26;  // seconds
			if (left <= 0)
				break;
			const int columns = static_cast<int>((1.0 - left * left * left * left) * gr_fb_width());
			if (!gr_gpu_slide(direction * (columns > 0 ? columns : 1), grab))
				break;
			grab = false;
		}
	}
	last = page;
	gr_flip();
}

"""
G.write_text(head + func + anchor + body + end + rest)
C.write_text(gfx)
H.write_text(minui)
shutil.copy(here.parent / "smooth/src/fox_motion.hpp", rec / "gui/fox_motion.hpp")
print("foxtransition: patched gui.cpp, graphics.cpp, minui.h")
