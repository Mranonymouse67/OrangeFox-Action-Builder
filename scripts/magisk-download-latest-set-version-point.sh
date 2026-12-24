#!/usr/bin/env bash
# Magisk - download latest, set version, point OrangeFox to it
set -euo pipefail
mkdir -p "${GITHUB_WORKSPACE}/magisk_dl"
# asset is named Magisk-vXX.Y.apk (NOT app-debug.apk); the apk is the installer zip
URL=$(curl -fsSL -H "Authorization: Bearer ${GITHUB_TOKEN}" \
  https://api.github.com/repos/topjohnwu/Magisk/releases/latest \
  | jq -r '.assets[].browser_download_url | select(test("/Magisk-v[0-9.]+\\.apk$"))' | head -n1)
[ -n "$URL" ] || { echo "::error::Magisk-v*.apk not found in latest release"; exit 1; }
echo "Downloading $URL"
wget -q -O "${GITHUB_WORKSPACE}/magisk_dl/Magisk.zip" "$URL"
cp "${GITHUB_WORKSPACE}/patches/magisk_ramdisk/magisk-callback.sh" "${GITHUB_WORKSPACE}/magisk_dl/"
chmod 0755 "${GITHUB_WORKSPACE}/magisk_dl/magisk-callback.sh"
echo "FOX_USE_SPECIFIC_MAGISK_ZIP=${GITHUB_WORKSPACE}/magisk_dl/Magisk.zip" >> "$GITHUB_ENV"
echo "FOX_LOCAL_CALLBACK_SCRIPT=${GITHUB_WORKSPACE}/magisk_dl/magisk-callback.sh" >> "$GITHUB_ENV"
MVER=$(basename "$URL" .apk | sed 's/^Magisk-v//')
echo "Magisk version: $MVER"

# The shown version ("Install Magisk X") is the GUI variable magisk_ver in
# bootable/recovery/gui/theme/*/ui.xml (it is not in variables.h)
cd "${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}/bootable/recovery"
mapfile -t UIS < <(grep -rl 'name="magisk_ver"' gui/theme --include=ui.xml)
[ "${#UIS[@]}" -gt 0 ] || { echo "::error::magisk_ver not found in any ui.xml (upstream changed?)"; exit 1; }
for f in "${UIS[@]}"; do
  sed -i -E "s|(name=\"magisk_ver\" value=\")[^\"]*(\")|\1${MVER}\2|" "$f"
  grep -n 'name="magisk_ver"' "$f"
done
