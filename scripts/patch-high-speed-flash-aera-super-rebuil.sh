#!/usr/bin/env bash
# Patch - High-speed flash (Aera + Super rebuild)
set -euo pipefail
KIT="${GITHUB_WORKSPACE}/patches/aera_fastflash_ofox12"
TREE="${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}"
REC="$TREE/bootable/recovery"
cd "$TREE"

# Modules the Aera payload code links against. A miss is only a warning:
# the module may be defined in a way this grep can't see, and the build
# will say for sure.
MISSING=()
for m in libxz libbz libzstd libprotobuf-cpp-lite update_metadata-protos ota_metadata_proto_cc; do
  if grep -rqE --include=Android.bp --include=Android.mk \
       "(name: *\"$m\"|LOCAL_MODULE *:= *$m\b)" build system external bootable 2>/dev/null; then
    echo "module present: $m"
  else
    MISSING+=("$m")
  fi
done
if [ "${#MISSING[@]}" -gt 0 ]; then
  echo "::warning::build modules not found in the synced tree: ${MISSING[*]} (the build may fail to link)"
fi

if grep -q GrowBlockDevicesToLiveSize system/core/fs_mgr/liblp/include/liblp/builder.h 2>/dev/null; then
  echo "liblp: GrowBlockDevicesToLiveSize present (Super size will be grown to the live size)"
else
  echo "::notice::liblp has no GrowBlockDevicesToLiveSize; that step is skipped (only matters for ported ROMs whose super image declares a smaller size)"
fi

# dry run first: stops here, before the long build, if an anchor changed upstream
bash "$KIT/apply_aera_fastflash.sh" --check "$REC"
bash "$KIT/apply_aera_fastflash.sh" "$REC"

# the revert backup is only for manual use; keep it out of the Soong source tree
rm -rf "$REC/.aera_fastflash_backup"

# (the apply script already adds the libsnapshot / liblp / fs_mgr includes the new Super code needs)
grep -qE "libsnapshot|liblp" "$REC/Android.mk" "$REC/Android.bp" 2>/dev/null \
  || echo "::warning::no libsnapshot/liblp reference found in bootable/recovery build files; link errors are possible"

git status --short | head -30
