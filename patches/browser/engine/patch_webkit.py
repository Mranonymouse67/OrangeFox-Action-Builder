#!/usr/bin/env python3
"""Make WPE WebKit run at 90 fps without a display. usage: patch_webkit.py <wpewebkit source>"""
import sys
from pathlib import Path

src = Path(sys.argv[1]) / "Source/WebKit"
FPS = 90


def edit(rel, old, new):
    p = src / rel
    s = p.read_text()
    if s.count(old) != 1:
        sys.exit(f"::error::{rel}: expected one {old!r}, found {s.count(old)}")
    p.write_text(s.replace(old, new))


# With no screen WebKit takes its frame clock from this timer, which is fixed at 60.
T = "UIProcess/glib/DisplayVBlankMonitorTimer.cpp"
edit(T, "DisplayVBlankMonitorThreaded(WebCore::FullSpeedFramesPerSecond)", f"DisplayVBlankMonitorThreaded({FPS})")
edit(T, "    std::this_thread::sleep_for(std::chrono::milliseconds(1000 / m_refreshRate));\n",
     """    // Fixed deadlines: the time spent between two calls does not slow the clock.
    using Clock = std::chrono::steady_clock;
    static thread_local Clock::time_point next;
    const auto now = Clock::now();
    next += std::chrono::microseconds(1000000 / m_refreshRate);
    if (next < now || next > now + std::chrono::seconds(1))
        next = now + std::chrono::microseconds(1000000 / m_refreshRate);
    std::this_thread::sleep_until(next);
""")
# The headless view holds frames back to 60 as well. The clock above sets the pace.
edit("WPEPlatform/wpe/headless/WPEViewHeadless.cpp", "(G_USEC_PER_SEC / 60)", "(G_USEC_PER_SEC / 240)")
# It uses EventLoopTaskGroup, which only reaches it through a header of a feature that is off here.
edit("../WebCore/loader/DocumentLoader.cpp", '#include "Event.h"\n', '#include "Event.h"\n#include "EventLoop.h"\n')
print(f"webkit: {FPS} fps")
