#!/usr/bin/env bash
# Patch - ro.orangefox.kernel from the boot image
cd ${GITHUB_WORKSPACE}/OrangeFox/fox_${MANIFEST_BRANCH}

# Auto-detect foxstart.sh (normally vendor/recovery/FoxExtras/sbin/foxstart.sh)
mapfile -t FILES < <(find . \( -path ./out -o -path ./.repo \) -prune -o -name foxstart.sh -type f -print)
if [ "${#FILES[@]}" -eq 0 ]; then
  echo "::error::foxstart.sh not found in the source tree"
  exit 1
fi
printf 'Found: %s\n' "${FILES[@]}"

# Read the kernel version from the boot image (boot partition of the current slot)
# instead of "uname -r"; only set ro.orangefox.kernel if a version was found
cat > "${RUNNER_TEMP}/foxstart-kernel.patch" <<'PATCH_EOF'
--- a/foxstart.sh
+++ b/foxstart.sh
@@ -480,6 +480,21 @@
    fi
 }

+# get the kernel version from the boot partition of the current slot
+# (fox-uname also reads a compressed kernel; grep is for a build without it)
+get_boot_kernel() {
+local slot=$(getprop "ro.boot.slot_suffix")
+local d=""
+local v=$(/system/bin/fox-uname --boot-kernel 2>/dev/null)
+   [ -n "$v" ] && { echo "$v"; return; }
+   for d in "/dev/block/bootdevice/by-name/boot$slot" "/dev/block/by-name/boot$slot"; do
+      [ -b "$d" ] || continue
+      v=$(grep -a -o -m1 'Linux version [0-9][^ ]*' "$d" 2>/dev/null | cut -d' ' -f3)
+      break
+   done
+   echo "$v"
+}
+
 # start, and mark that we have started
 start_script()
 {
@@ -494,7 +509,7 @@
    local D=$(file_getprop "$fox_cfg" "FOX_BUILD_DATE")
    [ -z "$D" ] && D=$(getprop "ro.bootimage.build.date")
    [ -z "$D" ] && D=$(getprop "ro.build.date")
-   OPS=$(uname -r)
+   OPS=$(get_boot_kernel)
    SYS_ROOT=$(has_system_root)
    [ "$SYS_ROOT" = "1" ] && SAR=$(is_SAR)
    echo "KERNEL=$OPS" >> $CFG
@@ -509,7 +524,7 @@
    echo "DEBUG: OrangeFox: FOX_SCRIPT_DATE=$SCRIPT_LASTMOD_DATE" >> $LOG
    $SETPROP orangefox.postinit.status 1
    $SETPROP ro.orangefox.sar "$SAR"
-   $SETPROP ro.orangefox.kernel "$OPS"
+   [ -n "$OPS" ] && $SETPROP ro.orangefox.kernel "$OPS"

    local fox_home="/sdcard/Fox"
    local fox_settings=$fox_home
PATCH_EOF

for f in "${FILES[@]}"; do
  if patch -R --dry-run -s "$f" < "${RUNNER_TEMP}/foxstart-kernel.patch" > /dev/null 2>&1; then
    echo "already patched: $f"
  elif patch --dry-run -s "$f" < "${RUNNER_TEMP}/foxstart-kernel.patch"; then
    patch "$f" < "${RUNNER_TEMP}/foxstart-kernel.patch"
    sh -n "$f"
  else
    echo "::error::foxstart-kernel.patch does not apply to $f (upstream changed?)"
    exit 1
  fi
done
