#!/usr/bin/env bash
# Patch - trim whitespace from the saved time zone
cd ${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}/bootable/recovery
python3 - <<'PY_EOF'
import sys
p = "data.cpp"
s = open(p, encoding="utf-8").read()
old = '\tstring TZ = GetStrValue(TW_TIME_ZONE_VAR);\n'
new = ('\tstring TZ = GetStrValue(TW_TIME_ZONE_VAR);\n'
       '\t// a trailing space (or newline) makes the POSIX TZ string invalid, and the clock falls back to UTC\n'
       '\tTZ.erase(TZ.find_last_not_of(" \\t\\r\\n") == string::npos ? 0 : TZ.find_last_not_of(" \\t\\r\\n") + 1);\n'
       '\tTZ.erase(0, TZ.find_first_not_of(" \\t\\r\\n") == string::npos ? TZ.size() : TZ.find_first_not_of(" \\t\\r\\n"));\n')
if "a trailing space (or newline)" in s:
    print("already patched: data.cpp"); sys.exit(0)
if s.count(old) != 1:
    print("::error::update_tz_environment_variables not found exactly once (upstream changed?)"); sys.exit(1)
open(p, "w", encoding="utf-8").write(s.replace(old, new, 1))
print("time zone string is now trimmed")
PY_EOF
sed -n '/void DataManager::update_tz_environment_variables/,/^}/p' data.cpp
