#!/usr/bin/env bash
# Aera fast flash -> OrangeFox 12.1 (bootable/recovery)
#
#   ./apply_aera_fastflash.sh /path/to/bootable/recovery          apply
#   ./apply_aera_fastflash.sh --check  /path/to/bootable/recovery  dry run, changes nothing
#   ./apply_aera_fastflash.sh --revert /path/to/bootable/recovery  undo a previous apply
#
# What goes in:
#   Aera      aera-otaripper (source; built by tools/aera-otaripper/build.sh) and the Aera payload
#             pipeline (review, target claim, shared-pool write, SHA-256 readback),
#             with anti-rollback (ARB) code and the unused extract-to-file path removed.
#             A few tiny stand-in headers sit next to it, see twrpinstall/aerafast/include.
#   AERA      also the snapshot-state check and COW helpers from AERA's partitionmanager.cpp
#   Khargosh  the Super handling (Grow recorded super size + reclaim the booted
#             slot's space), as TWPartitionManager::Rebuild_Logical_Group_For_High_Speed_Flash,
#             plus the UI: the High-speed flash options in Install and Advanced.
#   Glue      twrpinstall/fastflash.cpp and the hook in TWinstall_zip().
set -euo pipefail

HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
MODE=apply
ROOT=""
for a in "$@"; do
  case "$a" in
    --check)  MODE=check ;;
    --revert) MODE=revert ;;
    -h|--help) sed -n '2,19p' "$0"; exit 0 ;;
    *) ROOT="$a" ;;
  esac
done
ROOT="$(cd -- "${ROOT:-.}" && pwd)"
BK="$ROOT/.aera_fastflash_backup"

die()  { echo "ERROR: $*" >&2; exit 1; }
note() { echo "  $*"; }

[ -f "$ROOT/twrpinstall/twinstall.cpp" ] && [ -f "$ROOT/partitionmanager.cpp" ] \
  && [ -f "$ROOT/partitions.hpp" ] && [ -f "$ROOT/data.cpp" ] \
  && [ -d "$ROOT/gui/theme/portrait_hdpi/pages" ] \
  || die "$ROOT does not look like an OrangeFox bootable/recovery tree"
command -v python3 >/dev/null || die "python3 is required"

# ------------------------------------------------------------------ revert
if [ "$MODE" = revert ]; then
  [ -f "$BK/manifest.txt" ] || die "nothing to revert (no $BK/manifest.txt)"
  while IFS='|' read -r kind rel; do
    case "$kind" in
      mod) cp -p "$BK/files/$rel" "$ROOT/$rel"; note "restored $rel" ;;
      new) rm -rf "$ROOT/$rel"; note "removed  $rel" ;;
    esac
  done < "$BK/manifest.txt"
  find "$ROOT/twrpinstall/aerafast" "$ROOT/tools/aera-otaripper" -depth -type d -empty -delete 2>/dev/null || true
  # parents this kit may have created; rmdir only removes them if they are empty
  rmdir "$ROOT/tools" "$ROOT/twrpinstall/include" 2>/dev/null || true
  rm -rf "$BK"
  echo "Reverted."
  exit 0
fi

[ -f "$BK/manifest.txt" ] && die "already applied (run with --revert first)"
grep -q "fastflash.h" "$ROOT/twrpinstall/twinstall.cpp" \
  && die "twinstall.cpp already has the high-speed hook"

echo "Target tree : $ROOT"
echo "Mode        : $MODE"

# ------------------------------------------------------- build-time requirement
# The Khargosh "grow recorded super size" step calls
# MetadataBuilder::GrowBlockDevicesToLiveSize, which comes from the separate
# "liblp: Add GrowBlockDevicesToLiveSize" change in system/core.
AOSP="$(cd -- "$ROOT/../.." 2>/dev/null && pwd || true)"
LPH="$AOSP/system/core/fs_mgr/liblp/include/liblp/builder.h"
if [ -f "$LPH" ]; then
  if grep -q GrowBlockDevicesToLiveSize "$LPH"; then
    note "liblp: GrowBlockDevicesToLiveSize present"
  else
    echo "  WARNING: $LPH has no GrowBlockDevicesToLiveSize."
    echo "           Apply 'liblp: Add GrowBlockDevicesToLiveSize' in system/core first,"
    echo "           or recovery will not compile."
  fi
else
  echo "  NOTE: could not find system/core liblp from here; make sure"
  echo "        'liblp: Add GrowBlockDevicesToLiveSize' is applied in your tree."
fi

# ------------------------------------------------------------- stage the edits
STAGE="$(mktemp -d)"; trap 'rm -rf "$STAGE"' EXIT
ROOT="$ROOT" HERE="$HERE" STAGE="$STAGE" python3 - <<'PY'
import os, re, sys, shutil
ROOT, HERE, STAGE = os.environ["ROOT"], os.environ["HERE"], os.environ["STAGE"]
mods = {}      # rel path -> new text
def read(rel):
    return mods.get(rel) or open(os.path.join(ROOT, rel), encoding="utf-8").read()
def put(rel, text): mods[rel] = text
def fail(msg):
    print("ERROR: " + msg, file=sys.stderr); sys.exit(2)
def once(text, old, rel):
    n = text.count(old)
    if n != 1: fail(f"{rel}: expected exactly one match for {old.strip()[:60]!r}, found {n}")
def replace_once(rel, old, new):
    t = read(rel); once(t, old, rel); put(rel, t.replace(old, new, 1))

# ---- partitions.hpp: declaration -------------------------------------------
rel = "partitions.hpp"
t = read(rel)
m = re.findall(r'^[ \t]*bool Prepare_All_Super_Volumes\(\);.*$', t, re.M)
if len(m) != 1: fail("partitions.hpp: Prepare_All_Super_Volumes() anchor not unique")
decl = ('\n\tbool Rebuild_Logical_Group_For_High_Speed_Flash(const std::string& slot_suffix,\n'
        '\t\tconst std::vector<std::pair<std::string, uint64_t>>& partitions,\n'
        '\t\tconst std::string& declared_group_name, uint64_t declared_group_size,\n'
        '\t\tstd::map<std::string, std::string>* mapped_paths = nullptr);\t\t// rebuilds a Super group in one pass for a full-payload high-speed flash\n'
        '\t// a snapshot COW partition left in Super (name + size), as returned by Get_Snapshot_Cow_Partitions\n'
        '\tstruct AeraSnapshotCowPartition {\n\t\tstd::string name;\n\t\tuint64_t bytes;\n\t};\n'
        '\tbool Get_Snapshot_Cow_Partitions(std::vector<AeraSnapshotCowPartition>* partitions, bool* safe_to_remove);\t// AERA: false = unreadable; safe_to_remove = no pending OTA/merge\n'
        '\tbool Cancel_Pending_Snapshot_Update();\t\t// libsnapshot CancelUpdate, as update_engine does\n'
        '\tbool Remove_Snapshot_Cow_Partitions();\t\t// removes leftover snapshot COW partitions, only when the state is verified clean\n'
        '\tbool Set_Active_Slot_Checked(const std::string& slot);\t\t// like Set_Active_Slot, but false when the bootloader did not switch')
t = t.replace(m[0], m[0] + decl, 1)
put(rel, t)

# ---- partitionmanager.cpp: Khargosh super code + quiet details ----------------
rel = "partitionmanager.cpp"
t = read(rel)
anchor = "bool TWPartitionManager::Flash_Image(string& path, string& filename) {"
once(t, anchor, rel)
inc = open(os.path.join(HERE, "files/partitionmanager_hsf.inc"), encoding="utf-8").read()
t = t.replace(anchor, inc.rstrip("\n") + "\n\n" + anchor, 1)
pat = re.compile(r'(if \(DataManager::GetIntValue\(FOX_RUN_SURVIVAL_BACKUP\) != 1)\)(\s*\n\s*gui_msg\("update_part_details)')
if len(pat.findall(t)) != 2: fail("partitionmanager.cpp: update_part_details anchors not found (expected 2)")
t = pat.sub(r'\1 && !DataManager::GetIntValue("tw_quiet_details"))\2', t)
inc_anchor = re.search(r'^#include <.*$', t, re.M)
if not inc_anchor: fail("partitionmanager.cpp: no #include anchor")
need = ["android-base/file.h", "android-base/unique_fd.h", "fs_mgr_dm_linear.h",
        "liblp/liblp.h", "liblp/builder.h", "libsnapshot/snapshot.h", "fcntl.h", "sys/stat.h"]
block = "".join(f"#include <{h}>\n" for h in need if f"#include <{h}>" not in t)
block += ("#if defined(AB_OTA_UPDATER) && __has_include(<BootControlClient.h>)\n"
          "#include <BootControlClient.h>\n#define HSF_HAS_BOOT_CONTROL_CLIENT 1\n#endif\n")
t = t[:inc_anchor.end()] + "\n" + block.rstrip("\n") + t[inc_anchor.end():]
put(rel, t)

# ---- data.cpp: defaults ----------------------------------------------------------
replace_once("data.cpp", '  mData.SetValue("tw_wipe_cache", "0");\n',
 '  mData.SetValue("tw_wipe_cache", "0");\n'
 '  mData.SetValue("tw_high_speed_flash", "0");\n'
 '  mData.SetValue("tw_hsf_panel", "0");\n'
 '  mData.SetValue("tw_high_speed_skip_firmware", "1"); // 1 = do not flash firmware (default)\n')

# ---- twinstall.cpp: include + hook -------------------------------------------------
rel = "twrpinstall/twinstall.cpp"
replace_once(rel, '#include "installcommand.h"\n', '#include "installcommand.h"\n#include "fastflash.h"\n')
t = read(rel)
start = '\t\t\tLOGINFO("AB zip\\n");\n'
end   = '\t\t\tgui_warn("flash_ab_reboot=To flash additional zips, please reboot recovery to switch to the updated slot.");\n'
once(t, start, rel); once(t, end, rel)
i = t.index(start) + len(start); j = t.index(end) + len(end)
body = t[i:j]
body = "".join(("\t" + l if l.strip() else l) for l in body.splitlines(True))
hook = ('\n\t\t\tHighSpeedResult hs_res = TryHighSpeedAbInstall(path, Zip);\n'
        '\t\t\tif (hs_res == HighSpeedResult::kSucceeded) {\n'
        '\t\t\t\tDataManager::SetValue(FOX_ZIP_INSTALLER_CODE, 1); // mark as custom ROM install\n'
        '\t\t\t\t// the install finishes like any other A/B ROM flash: the shared tail\n'
        '\t\t\t\t// runs the post-ROM script (puts OrangeFox back after the ROM wrote\n'
        '\t\t\t\t// its own recovery image) and the caller\'s auto-reflash check then\n'
        '\t\t\t\t// sees the new slot\n'
        '\t\t\t\trun_rom_scripts = true;\n'
        '\t\t\t\tret_val = INSTALL_SUCCESS;\n'
        '\t\t\t} else if (hs_res == HighSpeedResult::kAborted) {\n'
        '\t\t\t\tret_val = INSTALL_ERROR;\n'
        '\t\t\t} else {\n'
        '\t\t\t\t// high-speed flash was off for this install, or this is an ADB sideload\n'
        '\t\t\t\t// (never used there): the normal update_engine path, exactly as before\n')
t = t[:i] + hook + body + "\t\t\t}\n" + t[j:]
put(rel, t)

# ---- twrpinstall/Android.bp -----------------------------------------------------------
rel = "twrpinstall/Android.bp"
srcs_old = '        "verifier.cpp",\n    ],\n    shared_libs: [\n        "librecovery_ui",'
srcs_new = ('        "verifier.cpp",\n'
            '        "fastflash.cpp",\n'
            '        "aerafast/aeraui/features/update/payload_extract.cpp",\n'
            '        "aerafast/aeraui/features/update/payload_inspector.cpp",\n'
            '        "aerafast/aeraui/features/update/payload_targets.cpp",\n'
            '    ],\n\n'
            '    // AERA pipeline: keep the stand-in headers first on the include path\n'
            '    local_include_dirs: [\n'
            '        "aerafast/include",\n'
            '        "aerafast",\n'
            '    ],\n\n'
            '    static_libs: [\n'
            '        "update_metadata-protos",\n'
            '        "ota_metadata_proto_cc",\n'
            '        "libprotobuf-cpp-lite",\n'
            '        "libxz",\n'
            '        "libbz",\n'
            '        "libzstd",\n'
            '    ],\n\n'
            '    shared_libs: [\n        "librecovery_ui",')
replace_once(rel, srcs_old, srcs_new)

# ---- Android.mk -------------------------------------------------------------------------
rel = "Android.mk"
t = read(rel)
m = re.findall(r'^LOCAL_STATIC_LIBRARIES \+= libavb libtwrpinstall .*$', t, re.M)
if len(m) != 1: fail("Android.mk: LOCAL_STATIC_LIBRARIES anchor not unique")
add = ('\n# high-speed flash (Aera pipeline)\n'
       'LOCAL_STATIC_LIBRARIES += libxz libbz ota_metadata_proto_cc\n'
       'ifneq ($(filter arm64,$(TARGET_ARCH)),)\n'
       '    TWRP_REQUIRED_MODULES += aera-otaripper\n'
       'endif')
put(rel, t.replace(m[0], m[0] + add, 1))

# ---- GUI ---------------------------------------------------------------------------------------
items = ('\t\t\t\t<listitem name="{@high_speed_flash_chk}">\n'
         '\t\t\t\t\t<condition var1="tw_has_boot_slots" var2="1"/>\n'
         '\t\t\t\t\t<data variable="tw_high_speed_flash"/>\n'
         '\t\t\t\t</listitem>\n'
         '\t\t\t\t<listitem name="{@high_speed_skip_firmware_chk}">\n'
         '\t\t\t\t\t<condition var1="tw_has_boot_slots" var2="1"/>\n'
         '\t\t\t\t\t<condition var1="tw_high_speed_flash" var2="1"/>\n'
         '\t\t\t\t\t<data variable="tw_high_speed_skip_firmware"/>\n'
         '\t\t\t\t</listitem>\n'
)
tail = ('\t\t\t\t<listitem name="{@inject_twrp_chk}">\n'
        '\t\t\t\t\t<condition var1="tw_has_injecttwrp" var2="1"/>\n'
        '\t\t\t\t\t<data variable="tw_inject_after_zip"/>\n'
        '\t\t\t\t</listitem>\n')
# install.xml has two such lists; the options list is the first one
rel = "gui/theme/portrait_hdpi/pages/install.xml"
t = read(rel)
k = t.find(tail)
if k < 0: fail(rel + ": inject_twrp_chk anchor not found")
k += len(tail)
put(rel, t[:k] + items + t[k:])
rel = "gui/theme/common/languages/en.xml"
anchor = '\t\t<string name="reflash_twrp_complete">'
t = read(rel)
m = re.findall(r'^[ \t]*<string name="reflash_twrp_complete">.*$', t, re.M)
if len(m) != 1: fail(rel + ": reflash_twrp_complete anchor not unique")
strings = ('\n\t\t<string name="high_speed_flash_chk">High-speed flash</string>'
           '\n\t\t<string name="high_speed_skip_firmware_chk">HSF: don\'t flash firmware</string>')
put(rel, t.replace(m[0], m[0] + strings, 1))

# ---- live panel: per-image progress on the flash screen -----------------------
# Only the flash_zip page changes. 12 rows: must match kPanelRows in fastflash.cpp.
PANEL_ROWS = 12
# Panel size: 1.5x the earlier look. The fixed font was 29, so 44; the row
# pitch was 44, so 66. Font size maps to about size*1.04 px, FiraCode is 0.6 em
# wide, so a character is about 27.5 px. The longest row is 36 characters
# ("check 100%"), about 990 px: on screen (48 + 990 < 1080) but 6 px past the
# console column. Shorten PanelRow() if that matters.
HSF_FONT_SIZE = 44
HSF_ROW_PITCH = 66
P = "gui/theme/portrait_hdpi/"
# a font of its own for the panel, next to the fixed font it replaces here
rel = P + "resources/images.xml"
t = read(rel)
m = re.findall(r'^[ \t]*<font name="fixed" filename="FiraCode-Regular.ttf" size="29"/>[ \t]*\r?\n', t, re.M)
if len(m) != 1: fail(rel + ": fixed font anchor not unique")
put(rel, t.replace(m[0], m[0] + m[0].replace('name="fixed"', 'name="hsf"').replace('size="29"', 'size="%d"' % HSF_FONT_SIZE), 1))
rel = P + "resources/vars.xml"
t = read(rel)
m = re.findall(r'^[ \t]*<variable name="console_y"[^\n]*\n', t, re.M)
if len(m) != 1: fail(rel + ": console_y anchor not unique")
tops = [("title", 504)] + [(str(i), 504 + HSF_ROW_PITCH * (i + 1)) for i in range(PANEL_ROWS)]
below = 504 + HSF_ROW_PITCH * (PANEL_ROWS + 1) + 18
extra = "".join(f'\t\t<variable name="hsf_y_{n}" value="{y}+%cutout_w%"/>\n' for n, y in tops)
extra += f'\t\t<variable name="hsf_console_y" value="{below}+%cutout_w%"/>\n'
extra += f'\t\t<variable name="hsf_console_h" value="%prep%-{552 + below - 504}"/>\n'
put(rel, t.replace(m[0], m[0] + extra, 1))

def console(panel_on, fixed):
    y, h = ("%hsf_console_y%", "%hsf_console_h%") if panel_on else ("%console_y%", "%console_action_height_big%")
    op = "" if panel_on else ' op="!="'
    font = '\t\t\t\t<font resource="fixed"/>\n' if fixed else ""
    return ('\t\t\t<console>\n'
            f'\t\t\t\t<placement x="%col1_x%" y="{y}" w="%console_width%" h="{h}"/>\n'
            f'\t\t\t\t<condition var1="use_fixed_font" var2="{int(fixed)}"/>\n'
            f'\t\t\t\t<condition var1="tw_hsf_panel"{op} var2="1"/>\n'
            + font + '\t\t\t</console>\n')
def label(name, var):
    return ('\t\t\t<text>\n'
            '\t\t\t\t<font resource="hsf" color="%text%"/>\n'
            f'\t\t\t\t<placement x="%col1_x%" y="%hsf_y_{name}%"/>\n'
            '\t\t\t\t<condition var1="tw_hsf_panel" var2="1"/>\n'
            f'\t\t\t\t<text>%{var}%</text>\n'
            '\t\t\t</text>\n')
template = ('\t\t<template name="hsf_flash_console">\n'
            '\t\t\t<template name="progress_bar"/>\n'
            '\t\t\t<template name="base_ex"/>\n'
            + "".join(console(on, fx) for on in (False, True) for fx in (False, True))
            + label("title", "tw_hsf_title")
            + "".join(label(str(i), f"tw_hsf_row{i}") for i in range(PANEL_ROWS))
            + '\t\t\t<image>\n'
              '\t\t\t\t<condition var1="tw_has_cancel" var2="0"/>\n'
              '\t\t\t\t<condition var1="tw_busy" var2="1"/>\n'
              '\t\t\t\t<placement x="%ab_back_x%" y="%ab_y%" placement="4"/>\n'
              '\t\t\t\t<image resource="actionbar_clear"/>\n'
              '\t\t\t</image>\n'
              '\t\t</template>\n\n')
rel = P + "pages/templates/base.xml"
t = read(rel)
m = re.findall(r'^[ \t]*<template name="action_page_console_big">', t, re.M)
if len(m) != 1: fail(rel + ": action_page_console_big anchor not unique")
put(rel, t.replace(m[0], template + m[0], 1))

rel = P + "pages/install.xml"
t = read(rel)
once(t, '<page name="flash_zip">', rel)
i = t.index('<page name="flash_zip">'); j = t.index('</page>', i)
page = t[i:j]
once(page, '<template name="base_console_cancel"/>', rel)
put(rel, t[:i] + page.replace('<template name="base_console_cancel"/>', '<template name="hsf_flash_console"/>') + t[j:])

# ---- new files ------------------------------------------------------------------------------------
new = []
def add_tree(src_rel, dst_rel):
    src = os.path.join(HERE, "files", src_rel)
    if os.path.isdir(src):
        for dp, _, fs in os.walk(src):
            for f in fs:
                s = os.path.join(dp, f)
                d = os.path.join(dst_rel, os.path.relpath(s, src))
                new.append((s, d))
    else:
        new.append((src, dst_rel))
add_tree("twrpinstall/aerafast", "twrpinstall/aerafast")
add_tree("twrpinstall/fastflash.cpp", "twrpinstall/fastflash.cpp")
add_tree("twrpinstall/include/fastflash.h", "twrpinstall/include/fastflash.h")
add_tree("tools/aera-otaripper", "tools/aera-otaripper")
for s, d in new:
    if os.path.exists(os.path.join(ROOT, d)):
        fail("would overwrite existing file: " + d)

# ---- write the stage ----------------------------------------------------------------------------------
os.makedirs(os.path.join(STAGE, "mods"), exist_ok=True)
with open(os.path.join(STAGE, "plan.txt"), "w") as plan:
    for rel, text in mods.items():
        p = os.path.join(STAGE, "mods", rel); os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, "w", encoding="utf-8").write(text)
        plan.write(f"mod|{rel}\n")
    for s, d in new:
        plan.write(f"new|{d}|{s}\n")
print("staged %d edits, %d new files" % (len(mods), len(new)))
PY

echo "Planned:"
awk -F'|' '$1=="mod"{print "  edit  "$2}' "$STAGE/plan.txt"
echo "  add   $(awk -F'|' '$1=="new"' "$STAGE/plan.txt" | wc -l) new files (twrpinstall/aerafast, twrpinstall/fastflash.*, tools/aera-otaripper)"

if [ "$MODE" = check ]; then echo "Check passed, nothing was changed."; exit 0; fi

# ------------------------------------------------------------------------ apply
mkdir -p "$BK/files"; : > "$BK/manifest.txt"
while IFS='|' read -r kind rel src; do
  case "$kind" in
    mod)
      mkdir -p "$BK/files/$(dirname "$rel")"
      cp -p "$ROOT/$rel" "$BK/files/$rel"
      echo "mod|$rel" >> "$BK/manifest.txt"
      cp "$STAGE/mods/$rel" "$ROOT/$rel" ;;
    new)
      mkdir -p "$ROOT/$(dirname "$rel")"
      cp -p "$src" "$ROOT/$rel"
      echo "new|$rel" >> "$BK/manifest.txt" ;;
  esac
done < <(awk -F'|' '$1=="mod"{print $1"|"$2"|"} $1=="new"{print $1"|"$2"|"$3}' "$STAGE/plan.txt")
chmod 0755 "$ROOT/tools/aera-otaripper/prebuilt/arm64/aera-otaripper" "$ROOT/tools/aera-otaripper/build.sh" 2>/dev/null || true

echo
echo "Applied. Backups and the revert list are in $BK"
echo "Revert with: $0 --revert $ROOT"
