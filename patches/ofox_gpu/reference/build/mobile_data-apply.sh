#!/usr/bin/env bash
# Add mobile data and the browser's GPU firmware to bootable/recovery.
# Usage: apply.sh <source tree root> <mobile: true|false> <firmware dir or "">
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="$1"; mobile="$2"; fw="$3"
rec="$tree/bootable/recovery"
out="$rec/fox_extras"
mk="$out/prebuilts.mk"
mkdir -p "$out"
: > "$mk"
mods=()

prebuilt() {  # <module> <class> <file in fox_extras> <dir in ramdisk> <installed name>
  cat >> "$mk" <<MK
include \$(CLEAR_VARS)
LOCAL_MODULE := $1
LOCAL_MODULE_CLASS := $2
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := $3
LOCAL_MODULE_PATH := \$(TARGET_RECOVERY_ROOT_OUT)/$4
LOCAL_MODULE_STEM := $5
LOCAL_CHECK_ELF_FILES := false
include \$(BUILD_PREBUILT)
MK
  mods+=("$1")
}

if [ "$mobile" = true ]; then
  for n in qrtr tqftpserv; do
    d="$tree/external/aera_$n"
    [ -e "$d" ] || git clone --depth 1 "https://github.com/AERA-Recovery/android_external_aera_$n" "$d"
  done
  # the sources are built from bootable/recovery, not from a device tree
  sed -i 's#//device:__subpackages__#//bootable/recovery:__subpackages__#g' "$tree/external/aera_tqftpserv/Android.bp"

  cp -a "$here/src/." "$out/"
  cp "$here/root/init.recovery.cellular.rc" "$here/apns-conf.xml" "$out/"
  cp "$here"/root/vendor/bin/* "$here"/root/vendor/lib64/*.so "$out/"
  for b in rmt_storage qrtr-ns pd-mapper; do prebuilt "fox_$b" EXECUTABLES "$b" vendor/bin "$b"; done
  prebuilt fox_libjson ETC libjson.so vendor/lib64 libjson.so
  # qrtr-ns and pd-mapper do not start without these
  for l in libqrtr libqmi_cci libqmi_common_so libqmi_encdec libqmi_csi; do
    prebuilt "fox_$l" ETC "$l.so" vendor/lib64 "$l.so"
  done
  prebuilt fox_apns_conf ETC apns-conf.xml system/etc apns-conf.xml
  prebuilt fox_cellular_rc ETC init.recovery.cellular.rc . init.recovery.cellular.rc
  mods+=(aera-cellular-provider aera-mobile-tftp aera-rat)

  rc="$rec/etc/init.rc"
  grep -q '^import /init.recovery.service.rc' "$rc" || { echo "::error::import anchor missing in init.rc"; exit 1; }
  grep -q 'init.recovery.cellular.rc' "$rc" ||
    sed -i '/^import \/init.recovery.service.rc/a import /init.recovery.cellular.rc' "$rc"
fi

if [ -n "$fw" ]; then
  for f in a630_sqe.fw gen6_3_26_0_zap.{b00,b01,b02,elf,mbn,mdt}; do
    [ -f "$fw/$f" ] || { echo "::error::GPU firmware $f not found"; exit 1; }
    cp "$fw/$f" "$out/"
    prebuilt "fox_fw_${f//./_}" ETC "$f" vendor/firmware "$f"
  done
fi

printf '\nLOCAL_PATH := bootable/recovery/fox_extras\n' | cat - "$mk" > "$mk.tmp"
mv "$mk.tmp" "$mk"

# the new modules must be required by the recovery binary, and defined
python3 - "$rec/Android.mk" "${mods[@]}" <<'PY'
import sys
path, mods = sys.argv[1], sys.argv[2:]
s = open(path).read()
anchor = "LOCAL_REQUIRED_MODULES += $(TWRP_REQUIRED_MODULES)"
i = s.find(anchor)
if i < 0:
    sys.exit("::error::LOCAL_REQUIRED_MODULES anchor not found in Android.mk")
i = s.index("\n", i) + 1
if mods:
    s = s[:i] + "LOCAL_REQUIRED_MODULES += " + " ".join(mods) + "\n" + s[i:]
s += "\ninclude bootable/recovery/fox_extras/prebuilts.mk\n"
open(path, "w").write(s)
PY
echo "extras added: ${mods[*]}"
