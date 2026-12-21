#!/usr/bin/env bash
# Applies the AERA high-speed-flash kit onto a Fox recovery tree without forking it.
#
#   FOX_DIR=/path/to/bootable/recovery ./apply.sh
#
# Optional: pull otaripper from your AERA checkout/clone instead of the bundled copy
#   AERA_DIR=/path/to/aera-clone                 (uses $AERA_DIR/$AERA_OTARIPPER_SUBDIR)
#   AERA_REPO=<git url> AERA_REF=<sha|tag>       (clones it into a temp dir first)
#   AERA_OTARIPPER_SUBDIR=tools/otaripper        (default)
set -euo pipefail
here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
: "${FOX_DIR:?set FOX_DIR to the recovery tree (the one containing twrpinstall/)}"
[ -f "$FOX_DIR/twrpinstall/twinstall.cpp" ] || { echo "not a Fox recovery tree: $FOX_DIR" >&2; exit 1; }
sub="${AERA_OTARIPPER_SUBDIR:-tools/otaripper}"

# 1) otaripper: AERA clone > git clone > bundled copy
src="$here/vendor/otaripper"
if [ -n "${AERA_REPO:-}" ]; then
  tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
  git clone --quiet "$AERA_REPO" "$tmp/aera"
  [ -z "${AERA_REF:-}" ] || git -C "$tmp/aera" checkout --quiet "$AERA_REF"
  AERA_DIR="$tmp/aera"
fi
if [ -n "${AERA_DIR:-}" ]; then
  [ -d "$AERA_DIR/$sub" ] || { echo "no $sub in $AERA_DIR" >&2; exit 1; }
  src="$AERA_DIR/$sub"
fi
[ -x "$src/prebuilt/arm64/aera-otaripper" ] || [ -f "$src/prebuilt/arm64/aera-otaripper" ] \
  || { echo "missing prebuilt/arm64/aera-otaripper in $src" >&2; exit 1; }
rm -rf "$FOX_DIR/otaripper"
cp -a "$src" "$FOX_DIR/otaripper"
rm -rf "$FOX_DIR/otaripper/source/target"
echo "otaripper: $(grep -m1 '^otaripper' "$FOX_DIR/otaripper/UPSTREAM" 2>/dev/null || echo unknown) from $src"

# 2) patches (idempotent: skip a patch that is already applied)
for p in "$here"/patches/*.patch; do
  # forward first: a patch that removes lines an earlier one added would
  # otherwise look "already applied" when tested in reverse
  if patch -p1 -d "$FOX_DIR" --dry-run -s -f < "$p" >/dev/null 2>&1; then
    patch -p1 -d "$FOX_DIR" --no-backup-if-mismatch < "$p"
  elif patch -p1 -d "$FOX_DIR" --dry-run -R -s -f < "$p" >/dev/null 2>&1; then
    echo "already applied: $(basename "$p")"
  else
    echo "patch does not apply cleanly: $(basename "$p")" >&2; exit 1
  fi
done
echo "done. Build the recovery as usual; aera-otaripper is pulled in via required modules."
