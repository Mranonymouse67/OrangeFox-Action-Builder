#!/usr/bin/env bash
# usage: install.sh <device tree>   e.g. .../device/xiaomi/sky
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; root="$1/recovery/root"
install -D -m 755 "$here/fox-gpu-clock.sh" "$root/system/bin/fox-gpu-clock.sh"
install -D -m 644 "$here/fox-gpu-clock.rc" "$root/vendor/etc/init/fox-gpu-clock.rc"
