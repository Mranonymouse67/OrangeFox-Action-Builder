#!/usr/bin/env python3
"""Partitions > Cancel Snapshots, below Merge Snapshots. Usage: apply.py <bootable/recovery>
Run after patches/fixes. Writes nothing unless every anchor matches. What it does: README.md"""
import pathlib, sys

rec = pathlib.Path(sys.argv[1])
done = {}

def edit(rel, old, new):
    p = rec / rel
    if p not in done:
        raw = p.read_bytes()
        done[p] = [raw.decode("utf-8", "surrogateescape").replace("\r\n", "\n"), b"\r\n" in raw]
    f = done[p]
    if f[0].count(old) != 1:
        sys.exit(f"::error::cancel_snapshots: expected one match in {rel}, found {f[0].count(old)}: {old.strip()[:90]!r}")
    f[0] = f[0].replace(old, new)

if "Cancel_Snapshots" in (rec / "partitions.hpp").read_text(errors="surrogateescape"):
    sys.exit(print("cancel_snapshots: already applied"))

code = (pathlib.Path(__file__).resolve().parent / "cancel_snapshots.inc").read_text()
edit("partitionmanager.cpp", "\nbool TWPartitionManager::Check_Pending_Merges() {\n",
     "\n" + code + "\nbool TWPartitionManager::Check_Pending_Merges() {\n")
p = rec / "partitions.hpp"
anchor = next((l for l in p.read_text(errors="surrogateescape").replace("\r\n", "\n").splitlines(True) if "bool Check_Pending_Merges();" in l), None)
if not anchor:
    sys.exit("::error::cancel_snapshots: no Check_Pending_Merges in partitions.hpp")
edit("partitions.hpp", anchor, anchor + "\tbool Cancel_Snapshots();  // back to the old ROM when an update is stuck\n")
edit("gui/objects.hpp", "\tint mergesnapshots(std::string arg);\n", "\tint mergesnapshots(std::string arg);\n\tint cancelsnapshots(std::string arg);\n")
edit("gui/action.cpp", "      ADD_ACTION(mergesnapshots);\n", "      ADD_ACTION(mergesnapshots);\n      ADD_ACTION(cancelsnapshots);\n")
edit("gui/action.cpp", "int GUIAction::mergesnapshots(string arg __unused) {\n", """int GUIAction::cancelsnapshots(string arg __unused) {
	operation_start("Cancel Snapshots");
	operation_end(PartitionManager.Cancel_Snapshots() ? 0 : 1);
	return 0;
}

int GUIAction::mergesnapshots(string arg __unused) {
""")
edit("gui/theme/portrait_hdpi/pages/advanced.xml", '\t\t\t\t<listitem name="{@unmap_super_devices}">\n', """\t\t\t\t<listitem name="{@cancel_snapshots=Cancel Snapshots}">
					<icon res="build"/>
					<condition var1="fox_branch" op="&gt;=" var2="11"/>
					<condition var1="fox_vab_device" var2="1"/>
					<action function="set">tw_back=part_manage</action>
					<action function="set">tw_action=cancelsnapshots</action>
					<action function="set">tw_text1={@cancel_snapshots=Cancel Snapshots}</action>
					<action function="set">tw_text2={@cancel_snapshots_1=For a ROM that is stuck on an update.}</action>
					<action function="set">tw_text3={@cancel_snapshots_2=Goes back to the ROM from before the update.}</action>
					<action function="set">tw_text4={@cancel_snapshots_3=Not possible once merging has started.}</action>
					<action function="set">tw_action_text1={@cancelling_snapshots=Cancelling Snapshots...}</action>
					<action function="set">tw_complete_text1={@cancel_snapshots_complete=Cancel Snapshots: done}</action>
					<action function="set">tw_slider_text={@swipe_to_confirm}</action>
					<action function="page">confirm_action</action>
				</listitem>
				<listitem name="{@unmap_super_devices}">
""")
for path, (text, crlf) in done.items():
    path.write_bytes((text.replace("\n", "\r\n") if crlf else text).encode("utf-8", "surrogateescape"))
print("cancel_snapshots: applied")
