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
edit(T, "\t// Convert the vector to a NULL-terminated char* array suitable for execv.\n", r'''	// Installers see the boot partition's kernel version, not the recovery's
	if (ztype == UPDATE_BINARY_ZIP_TYPE && access("/system/bin/fox-uname", X_OK) == 0) {
		std::string kernel;
		if (TWFunc::Exec_Cmd("/system/bin/fox-uname --boot-kernel", kernel) == 0 && !kernel.empty())
			gui_print("Installed kernel: %s\n", TWFunc::trim(kernel).c_str());
		else
			gui_print_color("warning", "The installed kernel's version cannot be read: this zip may see the recovery's.\n");
		args.insert(args.begin(), "/system/bin/fox-uname");
	}

	// Convert the vector to a NULL-terminated char* array suitable for execv.
''')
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
    static_libs: ["libz"],
    cflags: ["-Wall", "-Wno-unused-parameter"],
}
'''
for name, s in files.items():
    (rec / name).write_text(s, encoding="utf-8", errors="surrogateescape")
for name in ("fox_uname.c", "boot_kernel.h"):
    shutil.copy(here / name, rec / "gui" / name)
print("fox-uname: patched")
