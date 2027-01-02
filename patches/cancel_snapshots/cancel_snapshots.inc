// Partitions > Cancel Snapshots (patches/cancel_snapshots). EXPERIMENTAL.
// Clears a stuck Virtual A/B update in any state, also half merged or with /data gone, so that a ROM can be flashed again.
#ifndef FOX_METADATA
#define FOX_METADATA "/metadata"
#endif
bool TWPartitionManager::Cancel_Snapshots() {
	using android::snapshot::UpdateState;
	const std::string ota = FOX_METADATA "/ota";
	if (!android::base::GetBoolProperty("ro.virtual_ab.enabled", false)) {
		gui_print_color("error", "This device has no Virtual A/B snapshots.\n");
		return false;
	}
	// without /metadata the state would read as "none"
	TWPartition* metadata = Find_Partition_By_Path("/metadata");
	if (!metadata || !metadata->Mount(false)) {
		gui_print_color("error", "Cannot mount /metadata. Nothing was changed.\n");
		return false;
	}
	auto sm = android::snapshot::SnapshotManager::New();
	if (!sm) {
		gui_print_color("error", "Cannot open the snapshot manager. Nothing was changed.\n");
		return false;
	}
	const UpdateState state = sm->GetUpdateState();
	LOGINFO("cancel snapshots: state %d\n", static_cast<int>(state));
	if (state == UpdateState::None) {
		gui_print("No update is pending. Nothing to cancel.\n");
		return true;
	}

	fox_unmount_below("/super/");
	if (!Unmap_Super_Devices())
		LOGINFO("cancel snapshots: some partitions are still mapped\n");

	// libsnapshot refuses once merging started, and in recovery it cannot delete what lies in /data. So take the
	// update apart first and say it only just began: its own cancel then clears the rest, and tells the bootloader.
	// Only the folders of an OTA: /metadata/gsi has others.
	for (const std::string& folder : {ota + "/snapshots", std::string(FOX_METADATA "/gsi/ota")})
		if (TWFunc::Path_Exists(folder))
			TWFunc::removeDir(folder, true);
	mkdir((ota + "/snapshots").c_str(), 0755);	// it cannot cancel without this folder
	for (const char* name : {"/snapshot-boot", "/rollback-indicator", "/allow-forward-merge"})
		unlink((ota + name).c_str());
	android::snapshot::SnapshotUpdateStatus status;
	status.set_state(UpdateState::Initiated);
	std::string text;
	const bool written = status.SerializeToString(&text) && android::base::WriteStringToFile(text, ota + "/state");
	const bool cancelled = written && sm->CancelUpdate();
	sync();
	if (!cancelled || sm->GetUpdateState() != UpdateState::None) {
		LOGINFO("cancel snapshots: written %d, cancelled %d\n", written, cancelled);
		gui_print_color("error", "The update could not be cleared completely. Try again, and keep the log.\n");
		return false;
	}
	gui_print("The stuck update is cleared.\n");
	gui_print_color("warning", "The installed ROM may not start. Reboot to Recovery, then flash a full ROM zip.\n");
	return true;
}
