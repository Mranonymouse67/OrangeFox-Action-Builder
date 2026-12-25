#!/usr/bin/env python3
"""Run zip installers under fox-uname.  usage: apply.py <bootable/recovery>"""
import shutil, sys
from pathlib import Path

here = Path(__file__).resolve().parent
rec = Path(sys.argv[1])
files = {}

def edit(name, anchor, new):
    s = files.get(name) or (rec / name).read_text(encoding="utf-8", errors="surrogateescape")
    if s.count(anchor) != 1:
        sys.exit(f"::error::{name}: expected one match for {anchor!r}, found {s.count(anchor)}")
    files[name] = s.replace(anchor, new)

T = "twrpinstall/twinstall.cpp"
edit(T, "\t// Convert the vector to a NULL-terminated char* array suitable for execv.\n",
     "\t// Installers see the boot partition's kernel version, not the recovery's\n"
     "\tif (ztype == UPDATE_BINARY_ZIP_TYPE && access(\"/system/bin/fox-uname\", X_OK) == 0)\n"
     "\t\targs.insert(args.begin(), \"/system/bin/fox-uname\");\n\n"
     "\t// Convert the vector to a NULL-terminated char* array suitable for execv.\n")
M = "Android.mk"
line = "LOCAL_REQUIRED_MODULES += $(TWRP_REQUIRED_MODULES)"
edit(M, line, line + " fox-uname")
BP = "gui/Android.bp"
files[BP] = (rec / BP).read_text(encoding="utf-8", errors="surrogateescape") + '''
cc_binary {
    name: "fox-uname",
    recovery: true,
    srcs: ["fox_uname.c"],
    static_executable: true,
    cflags: ["-Wall", "-Wno-unused-parameter"],
}
'''
for name, s in files.items():
    (rec / name).write_text(s, encoding="utf-8", errors="surrogateescape")
shutil.copy(here / "fox_uname.c", rec / "gui/fox_uname.c")
print("fox-uname: patched")
