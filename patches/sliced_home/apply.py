#!/usr/bin/env python3
"""Merge the sliced home screen into the OrangeFox theme.

XML is merged three ways (source tree, base/, theirs/), so edits made by the
earlier patches survive. A conflict stops the build and changes nothing.
"""
import pathlib, shutil, subprocess, sys, tempfile

here = pathlib.Path(__file__).resolve().parent
theme = pathlib.Path(sys.argv[1]) / "bootable/recovery/gui/theme/portrait_hdpi"
results, conflicts = {}, []
with tempfile.TemporaryDirectory() as tmp:
    for new in sorted((here / "theirs").rglob("*")):
        if not new.is_file():
            continue
        rel = new.relative_to(here / "theirs")
        base, ours = here / "base" / rel, theme / rel
        if new.suffix != ".xml" or not base.exists():
            results[ours] = new.read_bytes()
            continue
        if not ours.exists():
            conflicts.append(f"{rel} (not in the source theme)")
            continue
        parts = []
        for name, path in (("ours", ours), ("base", base), ("theirs", new)):
            part = pathlib.Path(tmp) / name
            part.write_bytes(path.read_bytes().replace(b"\r\n", b"\n"))
            parts.append(str(part))
        merged = subprocess.run(["git", "merge-file", "-p", *parts], capture_output=True)
        if merged.returncode:
            conflicts.append(str(rel))
        else:
            results[ours] = merged.stdout
if conflicts:
    sys.exit("::error::sliced home does not merge: " + ", ".join(conflicts))
for path, data in results.items():
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
print(f"sliced home: {len(results)} files written")
