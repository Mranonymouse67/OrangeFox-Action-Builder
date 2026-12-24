#!/usr/bin/env bash
# Add build dependencies for High-speed flash
set -euo pipefail
TREE="${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}"
cd "$TREE"

# 1) Repos the Aera payload code links against. Only fetched when the
#    synced tree doesn't have them, and always from AOSP's 12.1 sources
#    (the AERA forks are Android 16 and are not compatible).
AOSP=https://android.googlesource.com/platform
add_repo() {  # <path in tree> <AOSP project>
  local path="$1" proj="$2" ref
  if [ -d "$path" ] && [ -n "$(ls -A "$path" 2>/dev/null)" ]; then
    echo "present: $path"
    return 0
  fi
  for ref in android12L-release android-12.1.0_r1; do
    if git clone --depth 1 -b "$ref" "$AOSP/$proj" "$path" 2>/dev/null; then
      echo "added: $path (AOSP $proj @ $ref)"
      return 0
    fi
    rm -rf "$path"
  done
  echo "::warning::could not fetch $proj into $path"
}
add_repo external/bzip2        external/bzip2          # libbz
add_repo external/xz-embedded  external/xz-embedded    # libxz
add_repo external/zstd         external/zstd           # libzstd
add_repo external/protobuf     external/protobuf       # libprotobuf-cpp-lite
add_repo system/update_engine  system/update_engine    # update_metadata-protos

# 2) liblp: GrowBlockDevicesToLiveSize (AERA-Recovery/android_system_core 245ef44).
#    Applied by text anchors, so it works on the 12.1 sources; if it doesn't
#    fit, nothing is changed and the build simply skips the grow step.
set +e
python3 - <<'PY'
import sys
d = "system/core/fs_mgr/liblp"
hp, cp = f"{d}/include/liblp/builder.h", f"{d}/builder.cpp"
h, c = open(hp).read(), open(cp).read()
if "GrowBlockDevicesToLiveSize" in h:
    print("liblp: GrowBlockDevicesToLiveSize already present"); sys.exit(0)
decl_anchor = "    bool UpdateBlockDeviceInfo(const std::string& partition_name, const BlockDeviceInfo& info);\n"
cpp_anchor = "\nbool MetadataBuilder::ResizePartition("
if (h.count(decl_anchor) != 1 or c.count(cpp_anchor) != 1
        or "GetBlockDevicePartitionName" not in c or "block_devices_" not in c):
    print("liblp: anchors not found"); sys.exit(3)
decl = (
    "\n    // Raise the recorded size of each block device to its real size.\n"
    "    // It only grows the size and never shrinks it, so old partitions stay valid.\n"
    "    // Returns true if at least one device was grown.\n"
    "    bool GrowBlockDevicesToLiveSize(const IPartitionOpener& opener);\n")
impl = (
    "bool MetadataBuilder::GrowBlockDevicesToLiveSize(const IPartitionOpener& opener) {\n"
    "    bool grown = false;\n"
    "    for (size_t i = 0; i < block_devices_.size(); i++) {\n"
    "        BlockDeviceInfo device_info;\n"
    "        if (!opener.GetInfo(GetBlockDevicePartitionName(i), &device_info)) {\n"
    "            continue;\n"
    "        }\n"
    "        LpMetadataBlockDevice& block_device = block_devices_[i];\n"
    "        if (device_info.size <= block_device.size) {\n"
    "            continue;\n"
    "        }\n"
    "        LINFO << \"Growing block device \" << i << \" from \" << block_device.size << \" to \"\n"
    "              << device_info.size;\n"
    "        block_device.size = device_info.size;\n"
    "        grown = true;\n"
    "    }\n"
    "    return grown;\n"
    "}\n")
h = h.replace(decl_anchor, decl_anchor + decl, 1)
c = c.replace(cpp_anchor, "\n" + impl + cpp_anchor, 1)
open(hp, "w").write(h); open(cp, "w").write(c)
print("liblp: GrowBlockDevicesToLiveSize added")
PY
rc=$?
set -e
if [ "$rc" -ne 0 ]; then
  echo "::warning::liblp patch not applied (rc=$rc); the Super 'grow to real size' step will be skipped"
fi
