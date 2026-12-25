#!/usr/bin/env bash
# usage: install.sh <android tree root> <worker out dir> <device path, e.g. device/xiaomi/sky>
# Patches the recovery source and puts the worker + libraries in the ramdisk.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; tree="$1"; out="$2"; device="$3"
test -f "$out/ofox-gpu-worker"
test -f "$out/lib/libvulkan_freedreno.so"
python3 "$here/apply.py" "$tree/bootable/recovery"
dest="$tree/$device/recovery/root/system/ofox-gpu"
mkdir -p "$dest"
cp -a "$out/." "$dest/"
chmod 755 "$dest/ofox-gpu-worker" "$dest"/lib/*   # artifacts lose the mode bits
du -sh "$dest"
