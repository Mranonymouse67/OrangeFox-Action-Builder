#!/usr/bin/env bash
# usage: install.sh <device tree>   e.g. .../device/xiaomi/sky
# Adds the static arm64 fastboot to the ramdisk as /system/bin/fastboot.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
echo "217b9be6ef86675709d30a4891cf3d2e441144fa89e251450a91aa0e5c7874ef  $here/fastboot" | sha256sum -c -
install -D -m 755 "$here/fastboot" "$1/recovery/root/system/bin/fastboot"
