#!/usr/bin/env python3
"""Trim the welcome banner to Build date, Build type and Support."""
import re
import sys

path = sys.argv[1] + "/twrp-functions.cpp"
with open(path, encoding="utf-8") as f:
    src = f.read()

new = r'''    gui_msg(Msg("fox_build_date=[Build date]: {1}")(DataManager::GetStrValue("FOX_BUILD_DATE_REAL").c_str()));
    gui_msg(Msg("fox_build_type=[Build type]: {1}")(FOX_BUILD_TYPE));
    gui_print("[Support]   : https://t.me/TheToplexy\n");
'''
if new in src:
    print("banner already patched")
    sys.exit(0)

# from the Release line down to the Guides/FAQ link
pattern = re.compile(r'^[ \t]*gui_msg\(Msg\("fox_release=.*?"fox_faq=[^\n]*\n', re.S | re.M)
src, count = pattern.subn(lambda m: new, src)
if count != 1:
    print("::error::welcome banner not found exactly once (upstream changed?)")
    sys.exit(1)

with open(path, "w", encoding="utf-8") as f:
    f.write(src)
print("welcome banner patched")
