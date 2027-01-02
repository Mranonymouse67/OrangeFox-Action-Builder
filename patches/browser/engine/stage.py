#!/usr/bin/env python3
"""Assemble the browser runtime. usage: stage.py <stage>
Keeps the data files of the stage and takes every program and library from this system."""
import re, shutil, subprocess, sys
from pathlib import Path

stage = Path(sys.argv[1])
lib = stage / "usr/lib"
# built from patched Mesa by the workflow; put in place by the package job
MESA = re.compile(r"(libEGL|libGLESv2|libgallium|libvulkan_freedreno)[.-].*|libvulkan_freedreno\.so")


def put(src, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.is_symlink() or dest.exists():
        dest.unlink()
    shutil.copy(Path(src).resolve(), dest)


def needed(path):
    out = subprocess.run(["readelf", "-dW", path], capture_output=True, text=True).stdout
    return re.findall(r"\(NEEDED\).*\[(.+)\]", out)


roots = [stage / "usr/bin/aera-browser-worker"]
put("/work/worker", roots[0])
for d in ("usr/libexec/wpe-webkit-2.0", "usr/lib/wpe-webkit-2.0/injected-bundle"):
    shutil.rmtree(stage / d, ignore_errors=True)
    for f in Path("/", d).iterdir():
        put(f, stage / d / f.name)
        roots.append(stage / d / f.name)
for f in list((lib / "gstreamer-1.0").iterdir()):
    mine = Path("/work/libgstaeraaudio.so") if f.name == "libgstaeraaudio.so" else Path("/usr/lib/gstreamer-1.0", f.name)
    if not mine.exists():
        print(f"::warning::no {f.name} in Alpine, left out")
        f.unlink()
        continue
    put(mine, f)
    roots.append(f)
for rel in ("usr/libexec/gstreamer-1.0/gst-plugin-scanner", "usr/lib/gio/modules/libgiognutls.so", "lib/ld-musl-aarch64.so.1"):
    put(Path("/", rel), stage / rel)
    roots.append(stage / rel)
for old in ("usr/bin/bwrap", "usr/bin/xdg-dbus-proxy"):  # only the sandbox of WebKit used them
    (stage / old).unlink(missing_ok=True)

for f in list(lib.glob("lib*")):
    if not MESA.match(f.name) and not f.name.startswith("libc.musl"):
        f.unlink()
# the Vulkan loader is opened at run time, the patched Mesa needs the rest
queue = roots + [f for f in lib.glob("lib*") if MESA.match(f.name)] + [lib / "dri/zink_dri.so"]
extra = ["libvulkan.so.1", "libdrm.so.2", "libzstd.so.1", "libexpat.so.1", "libxml2.so.2"]
have = set()
while queue or extra:
    names = [extra.pop()] if extra else needed(queue.pop())
    for n in names:
        if n in have or MESA.match(n) or n.startswith("libc.musl") or n.startswith("ld-musl"):
            continue
        src = next((p for p in (Path("/usr/lib", n), Path("/lib", n)) if p.exists()), None)
        if not src:
            sys.exit(f"::error::{n} is needed but not installed")
        put(src, lib / n)
        have.add(n)
        queue.append(lib / n)
icu = next(Path("/usr/share/icu").glob("*/icudt*.dat"))
if icu.parent.name != "76.1":  # the recovery sets ICU_DATA to this version
    sys.exit(f"::error::ICU is {icu.parent.name}, the recovery expects 76.1")
put(icu, stage / "usr/share/icu/76.1" / icu.name)
print(f"{len(have)} libraries")
