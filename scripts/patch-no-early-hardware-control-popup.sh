#!/usr/bin/env bash
# Patch - no early hardware control popup
cd ${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}/bootable/recovery
python3 - <<'PY_EOF'
import sys
p = "kernel_module_loader.cpp"
s = open(p, encoding="utf-8").read()
old = ('\tif (modules_loaded == 0)\n'
       '\t\tDataManager::SetValue("of_request_switch_control_mode" , "1");\n')
new = '\t// removed: no "enable hardware control" popup when no kernel module was loaded\n'
if new in s:
    print("already patched: kernel_module_loader.cpp"); sys.exit(0)
if s.count(old) != 1:
    print("::error::of_request_switch_control_mode block not found exactly once (upstream changed?)"); sys.exit(1)
open(p, "w", encoding="utf-8").write(s.replace(old, new, 1))
print("early hardware control popup removed")
PY_EOF
