#!/usr/bin/env bash
# usage: install.sh <android tree root>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; tree="$1"
python3 "$here/apply.py" "$tree/bootable/recovery"
