#!/usr/bin/env python3
"""Add the Adreno 613 to Turnip.  Usage: patch_a613.py <mesa source>
Same changes as the browser job makes, for the Android (bionic) build."""
import pathlib, re, sys

mesa = pathlib.Path(sys.argv[1])
chip = "0x06010300"

devices = mesa / "src/freedreno/common/freedreno_devices.py"
s = devices.read_text()
if "Adreno (TM) 613" not in s:
    m = re.search(r"^([ \t]*)GPUId\(612\),\n", s, re.M)
    if not m:
        sys.exit("::error::GPUId(612) anchor not found")
    name = '"Adreno (TM) 613"'
    ids = [f"GPUId(613, name={name})", f"GPUId(chip_id={chip}, name={name})",
           f"GPUId(chip_id=0xffff{chip[2:]}, name={name})"]
    s = s[:m.end()] + "".join(f"{m[1]}{i},\n" for i in ids) + s[m.end():]
    devices.write_text(s)

device = mesa / "src/freedreno/vulkan/tu_device.cc"
s, count = re.subn(r"return\s+device->info->props\.has_hw_multiview\s*\|\|\s*TU_DEBUG\(NOCONFORM\);",
                   "return true; /* A613 forced multiview */", device.read_text())
if count != 1:
    sys.exit("::error::tu_has_multiview anchor not found exactly once")
device.write_text(s)
