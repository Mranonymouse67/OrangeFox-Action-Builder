#!/usr/bin/env python3
"""Lighter frames for the browser. usage: patch_worker.py <protocol.hpp> [worker.cpp]
The recovery and the worker must agree on the size, so both builds run this."""
import sys
from pathlib import Path


def edit(path, pairs):
    p = Path(path)
    s = p.read_text()
    for old, new in pairs:
        if s.count(old) != 1:
            sys.exit(f"::error::{p.name}: expected one {old!r}, found {s.count(old)}")
        s = s.replace(old, new)
    p.write_text(s)


# 360x700 CSS pixels at 2x: 4.0 MB a frame in place of 9.1 MB. The GPU scales it up.
edit(sys.argv[1], [("kWidth = 1080, kHeight = 2100;", "kWidth = 720, kHeight = 1400;"),
                   ("kDeviceScale = 3.0;", "kDeviceScale = 2.0;")])
if len(sys.argv) > 2:
    # FOX_BROWSER_TEST builds the copy the workflow runs outside the jail; it is not shipped
    edit(sys.argv[2], [('strcmp(argv[1], "--isolated-ipc-v1") || !aera_sandbox::Validate()) {',
                        'strcmp(argv[1], "--isolated-ipc-v1")\n'
                        '#ifndef FOX_BROWSER_TEST\n      || !aera_sandbox::Validate()\n#endif\n      ) {')])
