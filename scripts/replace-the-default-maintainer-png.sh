#!/usr/bin/env bash
# Replace the default maintainer.png
# Use the maintainer.png from patches/ in this repo as the default one
SRC="${GITHUB_WORKSPACE}/patches/maintainer.png"
TREE="${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}"
if [ ! -f "$SRC" ]; then
  echo "::warning::maintainer.png not found in patches/; keeping the stock one"
  exit 0
fi

# Every copy of the stock image in the synced source (normally
# bootable/recovery/gui/theme/*/images/*/About/maintainer.png)
mapfile -t TARGETS < <(find "$TREE/bootable/recovery" "$TREE/vendor/recovery" \
  -name maintainer.png -type f 2>/dev/null)
if [ "${#TARGETS[@]}" -eq 0 ]; then
  echo "::error::no maintainer.png found in the synced source to replace"
  exit 1
fi
for t in "${TARGETS[@]}"; do
  cp -f "$SRC" "$t"
  echo "replaced: ${t#$TREE/}"
done
