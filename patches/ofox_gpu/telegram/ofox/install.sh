#!/usr/bin/env bash
# usage: install.sh <android tree root> <runtime dir with metadata.json> <device path, e.g. device/xiaomi/sky>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; tree="$1"; runtime="$2"; device="$3"
test -f "$runtime/metadata.json"
python3 "$here/apply.py" "$tree/bootable/recovery"
# The manifest goes inside the image, so recovery only unpacks this exact runtime.xz.
dest="$tree/$device/recovery/root/system/etc/ofox-telegram"
mkdir -p "$dest"
cp "$runtime/metadata.json" "$dest/metadata.json"
