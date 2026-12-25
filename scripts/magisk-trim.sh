#!/usr/bin/env bash
# Keep only assets/, META-INF/ and the ARM libs in Magisk.zip
set -euo pipefail
ZIP="${FOX_USE_SPECIFIC_MAGISK_ZIP:?Magisk zip path not set}"
before=$(stat -c%s "$ZIP")
mapfile -t DROP < <(unzip -Z1 "$ZIP" | grep -vE '^(assets/|META-INF/|lib/(arm64-v8a|armeabi-v7a)/)')
if [ "${#DROP[@]}" -gt 0 ]; then zip -q -d "$ZIP" "${DROP[@]}"; fi
for f in META-INF/com/google/android/update-binary assets/util_functions.sh \
         lib/arm64-v8a/libmagisk.so lib/armeabi-v7a/libmagisk.so; do
  unzip -Z1 "$ZIP" | grep -xF "$f" >/dev/null || { echo "::error::$f missing from Magisk.zip"; exit 1; }
done
echo "Magisk.zip: $before -> $(stat -c%s "$ZIP") bytes"
