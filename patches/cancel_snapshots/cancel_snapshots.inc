// Partitions > Cancel Snapshots (patches/cancel_snapshots): back to the old ROM when an update is stuck.
// Until merging starts, the slot the update came from is complete. libsnapshot does the cancelling.
bool TWPartitionManager::Cancel_Snapshots() {
	using android::snapshot::UpdateState;
	const std::string suffix = android::base::GetProperty("ro.boot.slot_suffix", "");
	if (!android::base::GetBoolProperty("ro.virtual_ab.enabled", false) || (suffix != "_a" && suffix != "_b")) {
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
	// this file names the slot the update was started from
	std::string source;
	android::base::ReadFileToString("/metadata/ota/snapshot-boot", &source);
	source = android::base::Trim(source);
	LOGINFO("cancel snapshots: state %d, booted from %s, update started from '%s'\n",
		static_cast<int>(state), suffix.c_str(), source.c_str());

	if (state == UpdateState::None) {
		gui_print("No update is pending. Nothing to cancel.\n");
		return true;
	}
	if (state != UpdateState::Initiated && state != UpdateState::Unverified) {
		gui_print_color("error", "Merging has started: the old ROM is already partly overwritten.\n");
		gui_print("Use Merge Snapshots to finish the update. Nothing was changed.\n");
		return false;
	}

	if (state == UpdateState::Unverified) {
		if (source != "_a" && source != "_b") {
			gui_print_color("error", "Cannot tell which slot has the old ROM. Nothing was changed.\n");
			return false;
		}
#ifdef AB_OTA_UPDATER
		// The finished update made its own slot active, and that slot cannot start without the snapshots.
		const std::string slot = source == "_a" ? "A" : "B";
		android::sp<IBootControl> module = IBootControl::getService();
		CommandResult result;
		result.success = false;
		if (module != nullptr) {
			auto ret = module->setActiveBootSlot(slot == "B" ? 1 : 0,
				[&result](const CommandResult& r) { result = r; });
			if (!ret.isOk())
				result.success = false;
		}
		if (!result.success) {
			gui_print_color("error", "Cannot switch to slot %s. Nothing was changed.\n", slot.c_str());
			return false;
		}
		Set_Active_Slot(slot);
		gui_print("Slot %s, with the ROM from before the update, is active.\n", slot.c_str());
#endif
		if (source != suffix) {
			// recovery runs from the new slot: libsnapshot cancels only from the old one
			gui_print_color("warning", "Reboot now: System starts the old ROM.\n");
			gui_print("To delete the update's files too, reboot to Recovery and cancel again.\n");
			return true;
		}
	}
	if (!sm->CancelUpdate() || sm->GetUpdateState() != UpdateState::None) {
		gui_print_color("error", "The update's files could not be deleted. See the log.\n");
		return false;
	}
	gui_print("The update was cancelled.\n");
	return true;
}
