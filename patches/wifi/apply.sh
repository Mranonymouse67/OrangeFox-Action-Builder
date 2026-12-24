#!/usr/bin/env bash
# Add on-demand Wi-Fi to bootable/recovery. Run after mobile_data/apply.sh,
# which installs qrtr-ns and pd-mapper.
# Usage: apply.sh <source tree root> <dir with the static tools>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="$1"; tools="$2"
rec="$tree/bootable/recovery"
out="$rec/fox_wifi"
mk="$out/prebuilts.mk"
[ -f "$rec/fox_extras/pd-mapper" ] || { echo "::error::Wi-Fi needs the mobile_data option"; exit 1; }
mkdir -p "$out"
printf 'LOCAL_PATH := bootable/recovery/fox_wifi\n' > "$mk"
mods=()

prebuilt() {  # <module> <class> <file> <dir in ramdisk> <installed name>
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

for f in wpa_supplicant wpa_cli busybox wlan_mac; do
  [ -f "$tools/$f" ] || { echo "::error::$tools/$f not found"; exit 1; }
  install -m 0755 "$tools/$f" "$out/$f"
  name="fox-$f"; [ "$f" != busybox ] || name=busybox_fox  # must start with "busybox"
  prebuilt "fox_wifi_$f" EXECUTABLES "$f" system/bin "$name"
done
cp "$here"/root/fox_wifi.sh "$here"/root/fox_udhcpc.sh "$here"/root/WCNSS_qcom_cfg.ini "$out/"
prebuilt fox_wifi_sh ETC fox_wifi.sh system/bin fox_wifi.sh
prebuilt fox_udhcpc_sh ETC fox_udhcpc.sh system/bin fox_udhcpc.sh
prebuilt fox_wcnss ETC WCNSS_qcom_cfg.ini vendor/firmware/wlan/qca_cld/adrastea WCNSS_qcom_cfg.ini

# KDE Connect file transfer: built from source, started unprivileged by the GUI
mkdir -p "$rec/foxkdc"
cp "$here"/../kdeconnect/foxkdc.cpp "$here"/../kdeconnect/json.hpp "$here"/../kdeconnect/Android.bp "$rec/foxkdc/"
mods+=(foxkdc)

# the Wi-Fi driver ships zipped; unpack it into the ramdisk, where the recovery
# looks for prebuilt modules
ko=qca_cld3_adrastea.ko
unzip -o -q "$here/modules/qca_cld3_adrastea.zip" "$ko" -d "$out" ||
  { echo "::error::cannot unpack $ko"; exit 1; }
[ "$(head -c 4 "$out/$ko" | tail -c 3)" = ELF ] || { echo "::error::$ko is not a kernel module"; exit 1; }
echo "$ko $(grep -a -m1 -o 'vermagic=[[:print:]]*' "$out/$ko" || true)"
# install it in /lib/modules, unless the device tree already has it there
if [ ! -f "$tree/${DEVICE_PATH:-device/xiaomi/sky}/recovery/root/lib/modules/$ko" ]; then
  prebuilt fox_wifi_ko ETC "$ko" lib/modules "$ko"
fi
# not loaded at boot: fox_wifi.sh loads the driver when Wi-Fi is turned on

python3 - "$rec/Android.mk" "${mods[@]}" <<'PY'
import sys
path, mods = sys.argv[1], sys.argv[2:]
s = open(path).read()
anchor = "LOCAL_REQUIRED_MODULES += $(TWRP_REQUIRED_MODULES)"
i = s.find(anchor)
if i < 0:
    sys.exit("::error::LOCAL_REQUIRED_MODULES anchor not found in Android.mk")
i = s.index("\n", i) + 1
s = s[:i] + "LOCAL_REQUIRED_MODULES += " + " ".join(mods) + "\n" + s[i:]
s += "\ninclude bootable/recovery/fox_wifi/prebuilts.mk\n"
open(path, "w").write(s)
PY
echo "wifi added: ${mods[*]}"
