#!/usr/bin/env python3
"""Bug fixes for the recovery itself. Usage: apply.py <bootable/recovery>
Run after the other patches. Writes nothing unless every anchor matches. What each part fixes: README.md"""
import pathlib, re, shutil, sys

here, rec = pathlib.Path(__file__).resolve().parent, pathlib.Path(sys.argv[1])
done = {}

def load(rel):
    p = rec / rel
    if p not in done:
        raw = p.read_bytes()
        done[p] = [raw.decode("utf-8", "surrogateescape").replace("\r\n", "\n"), b"\r\n" in raw]
    return done[p]

def edit(rel, old, new, count=1):
    f = load(rel)
    n = f[0].count(old)
    if n != count:
        sys.exit(f"::error::fixes: expected {count} match(es) in {rel}, found {n}: {old.strip()[:90]!r}")
    f[0] = f[0].replace(old, new)

if "fox_fixes.hpp" in load("partition.cpp")[0]:
    sys.exit(print("fixes: already applied"))

# ---- wipe and format: nothing of ours may hold /data, and no merge means nothing to unmap ----
edit("exclude.cpp", '#include "exclude.hpp"\n', '#include "exclude.hpp"\n#include "fox_fixes.hpp"\n\n'
     "std::atomic<bool> fox_scan_stop(false);\nstd::atomic<int> fox_scans_running(0);\n")
edit("exclude.cpp", "\twhile ((de = readdir(d)) != NULL) {\n\t\tFullPath = Path + \"/\";\n",
     "\twhile (!fox_scan_stop && (de = readdir(d)) != NULL) {\n\t\tFullPath = Path + \"/\";\n")
edit("partition.cpp", '#include "partitions.hpp"\n', '#include "partitions.hpp"\n#include "fox_fixes.hpp"\n')
edit("partition.cpp", "\tif (!base_partition->PreWipeEncryption())\n\t\tgoto exit;\n",
     "\tif (!base_partition->PreWipeEncryption())\n\t\tgoto exit;\n\n\tif (Mount_Point == \"/data\")\n\t\tfox_release_data(true);\n")
edit("partition.cpp", '\tif (!Mount(true))\n\t\treturn false;\n\n\tgui_msg("wiping_data=',
     '\tif (Mount_Point == "/data")\n\t\tfox_release_data(false);\n\tif (!Mount(true))\n\t\treturn false;\n\n\tgui_msg("wiping_data=')
edit("partition.cpp", '\t\tTWFunc::Exec_Cmd("dmctl delete userdata", false);\n\t\tusleep(32768);\n',
     '\t\t// a lazily unmounted /data keeps the device busy for a moment; formatting under it would fail\n'
     '\t\tfor (int i = 0; i < 20 && TWFunc::Path_Exists("/dev/block/mapper/userdata"); i++) {\n'
     '\t\t\tif (TWFunc::Exec_Cmd("dmctl delete userdata", false) == 0)\n\t\t\t\tbreak;\n'
     '\t\t\tusleep(250000);\n\t\t}\n\t\tusleep(32768);\n')
edit("partitionmanager.cpp", "\tif (!Unmap_Super_Devices()) {\n\t\tLOGERR(\"Unable to unmap dynamic partitions.\\n\");\n",
     "\t// Only a pending update needs the partitions unmapped. Without one, a busy partition is no reason to refuse.\n"
     "\tif (sm->GetUpdateState() == android::snapshot::UpdateState::None) {\n"
     "\t\tLOGINFO(\"No snapshot update is pending\\n\");\n\t\treturn true;\n\t}\n\n"
     "\tfox_unmount_below(\"/super/\");\n"
     "\tif (!Unmap_Super_Devices()) {\n\t\tLOGERR(\"Unable to unmap dynamic partitions.\\n\");\n")
edit("partitionmanager.cpp", '#include "partitions.hpp"\n', '#include "partitions.hpp"\n#include "fox_fixes.hpp"\n')

edit("partitions.hpp", "friend class TWPartitionManager;\n", "friend class TWPartitionManager;\nfriend void fox_mount_storage(const std::string& folder);\n")

# ---- file manager: open a storage folder only after mounting it ----
edit("gui/fileselector.cpp", "\td = opendir(folder.c_str());\n\tif (d == NULL) {\n\t\tLOGINFO(\"Unable to open '%s'\\n\"",
     "\tfox_mount_storage(folder);\n\td = opendir(folder.c_str());\n\tif (d == NULL) {\n\t\tLOGINFO(\"Unable to open '%s'\\n\"")
m = re.search(r'^#include "\.\./(?:data|partitions)\.hpp"\n', load("gui/fileselector.cpp")[0], re.M)
if not m:
    sys.exit("::error::fixes: no include anchor in gui/fileselector.cpp")
edit("gui/fileselector.cpp", m[0], m[0] + '#include "../fox_fixes.hpp"\n')

# ---- reflash after a ROM: compare the two recoveries, copy, check, and say how it ended ----
edit("orangefox.cpp", "\tif (DataManager::GetIntValue(TW_AUTO_REFLASHTWRP_VAR) && TWFunc::IsRecoveryOverwritten()) {\n"
     "\t\ttwrpRepacker repacker;\n\t\trepacker.Flash_Current_Twrp();\n\t\tTWFunc::IsRecoveryOverwritten(true);\n\t}\n",
     "\tfox_reflash_recovery();\n")
edit("orangefox.cpp", '#include "orangefox.hpp"\n', '#include "orangefox.hpp"\n#include "fox_fixes.hpp"\n')
edit("twrpRepacker.cpp", 'std::string command = "dd bs=1048576 if=" + src + " of=" + dest;',
     'std::string command = "dd bs=1048576 conv=fsync if=" + src + " of=" + dest;')

# ---- lock screen: a swipe up from anywhere in the lower half, at any speed ----
edit("gui/gesture.cpp", "\tint center = DataManager::GetIntValue(\"center_y\");\n\n\tif (state == TOUCH_START)\n"
     "\t\tvibrateLock = false; //Execute gesture action only one time\n",
     "\t// Measured from where the finger went down. The old test used the edge of the area and, for up and down,\n"
     "\t// also the middle of the screen: a quick swipe was past it before the next frame looked.\n"
     "\tstatic int fromX = 0, fromY = 0;\n\tif (state == TOUCH_START) {\n"
     "\t\tvibrateLock = false; //Execute gesture action only one time\n\t\tfromX = x;\n\t\tfromY = y;\n\t}\n")
edit("gui/gesture.cpp", "(mMode == 0 && y < mRenderY - mSensetivity && y > center) ||", "(mMode == 0 && fromY - y > mSensetivity) ||")
edit("gui/gesture.cpp", "(mMode == 1 && x < mRenderX - mSensetivity) ||", "(mMode == 1 && fromX - x > mSensetivity) ||")
edit("gui/gesture.cpp", "(mMode == 2 && x > mRenderX + mSensetivity + mRenderW) ||", "(mMode == 2 && x - fromX > mSensetivity) ||")
edit("gui/gesture.cpp", "(mMode == 3 && y > mRenderY + mSensetivity + mRenderH && y < center)", "(mMode == 3 && y - fromY > mSensetivity)")
V = "gui/theme/portrait_hdpi/"
edit(V + "pages/anywhere.xml", '<placement x="0" y="%unlock_gest_y%" w="%screen_w%" h="144"/>\n\t\t\t\t<fill color="#00000000"/>\n'
     '\t\t\t\t<settings side="0" sense="300" />',
     '<placement x="0" y="%unlock_area_y%" w="%screen_w%" h="%center_y%"/>\n\t\t\t\t<fill color="#00000000"/>\n'
     '\t\t\t\t<settings side="0" sense="180" />')
m = re.search(r'^[ \t]*<variable name="unlock_gest_y"[^\n]*\n', load(V + "resources/vars.xml")[0], re.M)
if not m:
    sys.exit("::error::fixes: unlock_gest_y not found in vars.xml")
# below the unlock icon in the middle of the screen
edit(V + "resources/vars.xml", m[0], m[0] + '\t\t<variable name="unlock_area_y" value="%center_y%+160"/>\n')

# ---- the pull-down panel has to know that the lock screen is an overlay ----
edit("gui/pages.hpp", "\tstd::string GetCurrentPage() const;\n", "\tstd::string GetCurrentPage() const;\n\tstd::string GetCurrentOverlay() const;\n")
edit("gui/pages.hpp", "\tstatic std::string GetCurrentPage();\n", "\tstatic std::string GetCurrentPage();\n\tstatic std::string GetCurrentOverlay();\n")
edit("gui/pages.cpp", "std::string PageSet::GetCurrentPage() const\n",
     'std::string PageSet::GetCurrentOverlay() const\n{\n\treturn mOverlays.empty() ? "" : mOverlays.back()->GetName();\n}\n\n'
     "std::string PageSet::GetCurrentPage() const\n")
edit("gui/pages.cpp", "std::string PageManager::GetCurrentPage()\n",
     'std::string PageManager::GetCurrentOverlay()\n{\n\treturn mCurrentSet ? mCurrentSet->GetCurrentOverlay() : "";\n}\n\n'
     "std::string PageManager::GetCurrentPage()\n")
if (rec / "gui/fox_shade.inc").exists():
    edit("gui/fox_shade.inc", "// Takes the place of PageManager::NotifyTouch.\nint touch(TOUCH_STATE state, int x, int y) {\n",
         "// Takes the place of PageManager::NotifyTouch.\nint touch(TOUCH_STATE state, int x, int y) {\n"
         "  // the lock screen needs every touch for itself, its swipe starts at the bottom edge too\n"
         "  if (!captured && !rc.captured && lock_overlay()) return PageManager::NotifyTouch(state, x, y);\n")
    edit("gui/fox_shade.inc", "// Nothing may jump pages before", "static bool lock_overlay() { return PageManager::GetCurrentOverlay() == \"lock\"; }\n"
         "// Nothing may jump pages before")
    edit("gui/fox_shade.inc", "return rc.unlocked && ", "return rc.unlocked && !lock_overlay() && ")

for p, (text, crlf) in done.items():
    p.write_bytes((text.replace("\n", "\r\n") if crlf else text).encode("utf-8", "surrogateescape"))
for name in ("fox_fixes.hpp", "fox_fixes.cpp"):
    shutil.copy(here / name, rec / name)
mk = rec / "Android.mk"
s = mk.read_text()
a = re.findall(r'^[ \t]*partitionmanager\.cpp \\\n', s, re.M)
if len(a) != 1:
    sys.exit(f"::error::fixes: partitionmanager.cpp found {len(a)} times in Android.mk")
mk.write_text(s.replace(a[0], a[0] + a[0].replace("partitionmanager.cpp", "fox_fixes.cpp")))
print("fixes: patched %d files" % (len(done) + 1))
