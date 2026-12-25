#!/usr/bin/env python3
"""Runs apply.py on a tree rebuilt from reference/: minuitwrp files are real, the
gui files are only the context lines of the browser patch."""
import shutil, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[3]
patch = (root / "reference/build/orangefox-browser.patch").read_text()

def side(path, keep):
    out = []
    for chunk in patch.split("\ndiff --git "):
        if f"+++ b/{path}\n" not in chunk:
            continue
        hunk = False
        for line in chunk.split("\n"):
            if line.startswith("@@"):
                hunk = True
            elif hunk and line[:1] in (" ", keep):
                out.append(line[1:])
    return "\n".join(out) + "\n"

GUI = ["Android.mk", "gui/Android.bp", "gui/objects.hpp", "gui/pages.cpp",
       "gui/theme/portrait_hdpi/pages/advanced.xml", "gui/theme/portrait_hdpi/ui.xml"]

def run(script, rec):
    r = subprocess.run([sys.executable, str(script), str(rec)], capture_output=True, text=True)
    print(" ", script.parent.name, r.returncode, (r.stdout + r.stderr).strip())
    return r.returncode

tg = root / "telegram/ofox/apply.py"
for name, keep in (("clean", "-"), ("browser", "+")):
    for gpu_first in (False, True):
        rec = Path(tempfile.mkdtemp())
        shutil.copytree(root / "reference/ofox", rec, dirs_exist_ok=True)
        for f in GUI:
            (rec / f).parent.mkdir(parents=True, exist_ok=True)
            (rec / f).write_text(side(f, keep))
        print(name, "gpu first" if gpu_first else "telegram first")
        order = [root / "apply.py", tg] if gpu_first else [tg, root / "apply.py"]
        assert [run(s, rec) for s in order] == [0, 0]
        bp = (rec / "gui/Android.bp").read_text()
        for item in ('"telegram/app.cpp"', '"libcrypto"', '"libxz"', "xz-embedded"):
            assert item in bp, item
        assert bp.count('"libcrypto"') == 1
        assert "res_load_photo_fd" in (rec / "minuitwrp/resources.cpp").read_text()
        assert run(tg, rec) != 0  # refuses to apply twice
        shutil.rmtree(rec)
print("apply.py ok")
