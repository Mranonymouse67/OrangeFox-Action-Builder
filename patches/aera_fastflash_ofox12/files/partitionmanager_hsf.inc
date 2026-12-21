// GrowBlockDevicesToLiveSize only exists when the separate "liblp: Add
// GrowBlockDevicesToLiveSize" change is in system/core. Detect it at compile
// time so the recovery still builds without it (the grow step is then skipped).
namespace {
template <typename T>
auto HsGrowToLive(T* b, int) -> decltype(b->GrowBlockDevicesToLiveSize(android::fs_mgr::PartitionOpener()), bool()) {
	return b->GrowBlockDevicesToLiveSize(android::fs_mgr::PartitionOpener());
}
template <typename T>
bool HsGrowToLive(T*, long) { return false; }

// A logical partition is mapped when its node exists in /dev/block/mapper (the
// same test AERA's COW cleanup below uses).
bool HsLogicalIsMapped(const std::string& name) {
	struct stat st {};
	return lstat(("/dev/block/mapper/" + name).c_str(), &st) == 0;
}

// Releases a logical partition's mapping before Super metadata is rewritten.
// An unmapped partition counts as released (the usual case for the target
// slot); failure to remove a mapped one means it is still in use.
bool HsReleaseLogical(const std::string& name) {
	if (!HsLogicalIsMapped(name))
		return true;
	if (android::fs_mgr::DestroyLogicalPartition(name))
		return true;
	return !HsLogicalIsMapped(name);
}
}  // namespace

// Copied from AERA (AERA-Recovery/android_bootable_recovery, partitionmanager.cpp):
// AeraSnapshotStateIdle, Get_Snapshot_Cow_Partitions, Remove_Snapshot_Cow_Partitions.
// Two guards so they still build on older trees: IsCancelUpdateSafe() is only
// called if libsnapshot has it, and the boot-control merge-status check is only
// built if the tree has BootControlClient.h (HSF_HAS_BOOT_CONTROL_CLIENT is set
// by the include block that apply_aera_fastflash.sh adds at the top of this file).
namespace {
template <typename T>
auto HsCancelUpdateSafe(T* s, int) -> decltype(s->IsCancelUpdateSafe(), bool()) {
	return s->IsCancelUpdateSafe();
}
template <typename T>
bool HsCancelUpdateSafe(T*, long) { return true; }
}  // namespace

bool AeraSnapshotStateIdle(TWPartitionManager* manager, bool has_cows = false) {
	if (!has_cows && !android::base::GetBoolProperty("ro.virtual_ab.enabled", false) &&
		!android::base::GetBoolProperty("ro.aera.virtual_ab", false) &&
		!android::base::GetBoolProperty("ro.virtual_ab.userspace.snapshots.enabled", false)) return true;
	auto* metadata = manager->Find_Partition_By_Path("/metadata");
	if (!metadata || !metadata->Mount(false)) return false;
	// GetUpdateState() treats unreadable/corrupt state as None. Verify the
	// state file ourselves as well, so missing metadata never authorizes erasure.
	android::base::unique_fd fd(open("/metadata/ota/state", O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
	if (fd < 0) {
		if (errno != ENOENT) return false;
	} else {
		struct stat st{};
		std::string state;
		if (fstat(fd.get(), &st) || !S_ISREG(st.st_mode) || st.st_size > 65536 ||
			!android::base::ReadFdToString(fd.get(), &state)) return false;
		android::snapshot::SnapshotUpdateStatus status;
		if (status.ParseFromString(state)) {
			if (status.state() != android::snapshot::UpdateState::None) return false;
		} else if (state != "none") return false; // Legacy libsnapshot format.
	}
	auto snapshots = android::snapshot::SnapshotManager::NewForFirstStageMount();
	if (!snapshots || snapshots->GetUpdateState() != android::snapshot::UpdateState::None ||
		!HsCancelUpdateSafe(snapshots.get(), 0)) return false;
#ifdef HSF_HAS_BOOT_CONTROL_CLIENT
	const auto boot = android::hal::BootControlClient::WaitForService();
	if (!boot) return false;
	const auto merge = boot->getSnapshotMergeStatus();
	using MergeStatus = aidl::android::hardware::boot::MergeStatus;
	if (merge != MergeStatus::NONE && merge != MergeStatus::CANCELLED) return false;
#endif
	return true;
}

// Rebuilds the target slot's dynamic partition group for a full payload. All
// partitions are removed and re-added at their final sizes in one pass, so the
// order of resizing cannot starve a later partition.
//
// The layout starts from the booted slot's metadata. If the payload declares a
// group name and size, the name must match the device's and the declared size
// is used. The booted slot's space is reclaimed only if the ROM does not fit.
bool TWPartitionManager::Rebuild_Logical_Group_For_High_Speed_Flash(
		const std::string& slot_suffix,
		const std::vector<std::pair<std::string, uint64_t>>& partitions,
		const std::string& declared_group_name, uint64_t declared_group_size,
		std::map<std::string, std::string>* mapped_paths) {
	if (mapped_paths)
		mapped_paths->clear();
	if (partitions.empty())
		return true;

	if (!AeraSnapshotStateIdle(this)) {
		LOGINFO("Refusing to rebuild the logical group while a snapshot update is active\n");
		gui_print_color("error", "  ERROR: Super layout: an Android snapshot update is active\n");
		return false;
	}

	const uint32_t metadata_slot = android::fs_mgr::SlotNumberForSlotSuffix(slot_suffix);
	const std::string super_device = Get_Super_Partition();

	// Start from the BOOTED slot's table, as update_engine does: it is the one that
	// describes what is really in use. The target slot's own table can be stale, and
	// building from it could hand out space the booted ROM occupies without the
	// "not enough room" warning. The last argument keeps the booted slot's entries.
	const std::string source_suffix = (slot_suffix == "_b") ? "_a" : "_b";
	const uint32_t source_slot = android::fs_mgr::SlotNumberForSlotSuffix(source_suffix);
	auto builder = MetadataBuilder::NewForUpdate(android::fs_mgr::PartitionOpener(),
			super_device, source_slot, metadata_slot, true /* always_keep_source_slot */);
	if (!builder) {
		LOGINFO("Unable to read logical partition metadata from '%s'\n", super_device.c_str());
		gui_print_color("error", "  ERROR: Super layout: can't read the Super metadata\n");
		return false;
	}

	// A ported ROM flashes a raw super image, which carries its own table
	// and can say the super is smaller than it really is. Raise the
	// recorded size to the real device size so the layout below can use
	// all of it. This only grows the size and never shrinks it.
	if (HsGrowToLive(builder.get(), 0))
		LOGINFO("Super: raised the recorded size to the real device size\n");

	// leftover COW entries hold space; the snapshot state was verified idle above
	builder->RemoveGroupAndPartitions("cow");

	// find the group from the booted slot's partitions (the target slot may have no
	// entries at all), falling back to the target's, then name it for the target
	std::string group_name;
	uint64_t group_max_size = 0;
	for (const std::string& suffix : {source_suffix, slot_suffix}) {
		for (auto& kv : partitions) {
			auto* existing = builder->FindPartition(kv.first + suffix);
			if (!existing)
				continue;
			const std::string g = existing->group_name();
			auto* found = builder->FindGroup(g);
			if (!found || g.size() <= suffix.size() ||
			    g.compare(g.size() - suffix.size(), suffix.size(), suffix) != 0)
				continue;
			group_name = g.substr(0, g.size() - suffix.size()) + slot_suffix;
			group_max_size = found->maximum_size();
			break;
		}
		if (!group_name.empty())
			break;
	}
	if (group_name.empty()) {
		LOGINFO("Couldn't find which group these partitions belong to\n");
		gui_print_color("error", "  ERROR: Super layout: can't tell which group these partitions belong to\n");
		return false;
	}

	// everything above is read-only; nothing has been touched yet, so these
	// checks can still bail out for free
	if (!declared_group_name.empty() && declared_group_size > 0) {
		const std::string declared_full_name = declared_group_name + slot_suffix;
		if (group_name != declared_full_name) {
			LOGINFO("Payload declares group '%s' but the device's partitions are in group '%s' -- refusing to guess\n",
				declared_full_name.c_str(), group_name.c_str());
			gui_print_color("error", "  ERROR: Super layout: the device's group doesn't match the one this ROM declares\n");
			return false;
		}
		if (declared_group_size != group_max_size)
			LOGINFO("Group '%s': using the payload's declared size %llu instead of the device's current %llu\n",
				group_name.c_str(), (unsigned long long)declared_group_size,
				(unsigned long long)group_max_size);
		group_max_size = declared_group_size;
	} else {
		LOGINFO("Group '%s': payload declared no group size, keeping the device's current %llu\n",
			group_name.c_str(), (unsigned long long)group_max_size);
	}

	// release any of these that happen to be mapped right now -- can't
	// touch their metadata while they're mapped. The target slot is normally
	// not mapped at all (recovery booted from the other one), which is fine.
	for (auto& kv : partitions) {
		if (!HsReleaseLogical(kv.first + slot_suffix)) {
			LOGINFO("Unable to release the mapping of '%s%s'\n", kv.first.c_str(), slot_suffix.c_str());
			gui_print_color("error", "  ERROR: Super layout: '%s%s' is still in use and can't be released. Super metadata was not changed.\n",
				kv.first.c_str(), slot_suffix.c_str());
			return false;
		}
	}

	// drop everything belonging to the target slot (in memory only until committed)
	for (const std::string& g : builder->ListGroups()) {
		if (g.size() > slot_suffix.size() &&
		    g.compare(g.size() - slot_suffix.size(), slot_suffix.size(), slot_suffix) == 0)
			builder->RemoveGroupAndPartitions(g);
	}
	if (!builder->AddGroup(group_name, group_max_size)) {
		LOGINFO("Unable to re-add group '%s'\n", group_name.c_str());
		gui_print_color("error", "  ERROR: Super layout: can't rebuild the group\n");
		return false;
	}

	uint64_t total_requested = 0;
	for (auto& kv : partitions)
		total_requested += kv.second;
	if (total_requested > group_max_size) {
		LOGINFO("This ROM needs %llu bytes but the group only allows %llu\n",
			(unsigned long long)total_requested, (unsigned long long)group_max_size);
		gui_print_color("error", "  ERROR: Super layout: this ROM is too big for the Super group on this device\n");
		return false;
	}

	// adds every partition of this ROM to the group. on failure, says
	// which one did not fit.
	auto lay_out = [&](std::string* failed_name, uint64_t* failed_size) -> bool {
		for (auto& kv : partitions) {
			std::string pname = kv.first + slot_suffix;
			auto* p = builder->AddPartition(pname, group_name,
					LP_PARTITION_ATTR_READONLY);	// as stock OTAs; flashing maps with force_writable
			if (!p || !builder->ResizePartition(p, kv.second)) {
				*failed_name = pname;
				*failed_size = kv.second;
				return false;
			}
		}
		return true;
	};

	std::string failed_name;
	uint64_t failed_size = 0;
	if (!lay_out(&failed_name, &failed_size)) {
		LOGINFO("Couldn't fit '%s' (%llu bytes) next to the booted slot's partitions\n",
			failed_name.c_str(), (unsigned long long)failed_size);

		// The old ROM in the booted slot still holds its space. Nothing has
		// been written yet, so start this slot's layout over, and this time
		// give up the booted slot's partitions, like update_engine does
		// when it flashes in recovery. Its data is only overwritten when
		// the flash really starts.
		bool dropped_any = false;
		gui_print_color("warning", "  NOT ENOUGH ROOM beside the booted slot: its Super partitions will be released and overwritten\n");
		builder->RemoveGroupAndPartitions(group_name);
		for (const std::string& g : builder->ListGroups()) {
			if (g.size() <= source_suffix.size() ||
			    g.compare(g.size() - source_suffix.size(), source_suffix.size(), source_suffix) != 0)
				continue;
			for (auto* sp : builder->ListPartitionsInGroup(g)) {
				const std::string pn = sp->name();
				// recovery keeps the booted slot mounted (system_root, vendor, ...): unmount before releasing
				const bool has_suffix = pn.size() > source_suffix.size() &&
					pn.compare(pn.size() - source_suffix.size(), source_suffix.size(), source_suffix) == 0;
				const std::string bare = has_suffix ? pn.substr(0, pn.size() - source_suffix.size()) : pn;
				std::vector<std::string> mount_points = {"/" + bare};
				if (bare == "system") {
					mount_points.push_back(Get_Android_Root_Path());
					mount_points.push_back("/system");
				}
				for (const auto& mp : mount_points) {
					TWPartition* twp = Find_Partition_By_Path(mp);
					if (twp && twp->Is_Mounted())
						twp->UnMount(false);
				}
				if (!HsReleaseLogical(pn)) {
					LOGINFO("Unable to release the booted slot's '%s'\n", pn.c_str());
					gui_print_color("error", "  ERROR: Super layout: the booted slot's '%s' is still in use and can't be released. Super metadata was not changed.\n", pn.c_str());
					return false;
				}
			}
			LOGINFO("Dropping the booted slot's group '%s' to make room\n", g.c_str());
			builder->RemoveGroupAndPartitions(g);
			dropped_any = true;
		}
		if (!dropped_any || !builder->AddGroup(group_name, group_max_size) ||
		    !lay_out(&failed_name, &failed_size)) {
			LOGINFO("Unable to add/size partition '%s' at %llu bytes\n",
				failed_name.c_str(), (unsigned long long)failed_size);
			gui_print_color("error", "  ERROR: Super layout: '%s' (%.2f GiB) doesn't fit in group '%s'\n", failed_name.c_str(),
				(double)failed_size / (1ULL << 30), group_name.c_str());
			return false;
		}
	}

	auto updated = builder->Export();
	if (!updated) {
		gui_print_color("error", "  ERROR: Super layout: can't prepare the rebuilt metadata\n");
		return false;
	}
	if (!android::fs_mgr::UpdatePartitionTable(super_device, *updated, metadata_slot)) {
		LOGINFO("Failed to commit the rebuilt Super partition table\n");
		gui_print_color("error", "  ERROR: Super layout: can't write the rebuilt metadata\n");
		return false;
	}

	for (auto& kv : partitions) {
		std::string pname = kv.first + slot_suffix;
		android::fs_mgr::CreateLogicalPartitionParams params = {
			.block_device = super_device,
			.metadata_slot = metadata_slot,
			.partition_name = pname,
			.force_writable = true,
			.timeout_ms = std::chrono::seconds(5),
		};
		std::string mapped_path;
		if (!android::fs_mgr::CreateLogicalPartition(params, &mapped_path)) {
			LOGINFO("Unable to map '%s' after rebuild\n", pname.c_str());
			gui_print_color("error", "  ERROR: Super layout: can't map '%s' after the rebuild\n", kv.first.c_str());
			return false;
		}
		if (mapped_paths)
			(*mapped_paths)[kv.first] = mapped_path;
		TWPartition* twp = PartitionManager.Find_Partition_By_Path("/" + kv.first);
		if (twp) {
			twp->Set_Block_Device(mapped_path);
			twp->Update_Size(true);
		}
	}

	LOGINFO("rebuilt logical group '%s' for %zu partitions, total %llu of %llu bytes\n",
		group_name.c_str(), partitions.size(),
		(unsigned long long)total_requested, (unsigned long long)group_max_size);
	return true;
}


// Switches the bootloader's active slot and says whether it really worked.
// Set_Active_Slot() cannot be used to check: it updates recovery's own idea of the
// slot even when the bootloader call fails (or the boot HAL is missing), and it
// returns early without calling the HAL when recovery already shows that slot.
// The high-speed flash switches slots only after every image is written and
// verified, so the answer has to be real: on false the caller must say so,
// because rebooting would start the OLD slot while the screen claimed the switch.
bool TWPartitionManager::Set_Active_Slot_Checked(const std::string& slot) {
	if (slot != "A" && slot != "B") {
		LOGERR("Set_Active_Slot_Checked: invalid slot '%s'\n", slot.c_str());
		return false;
	}
#ifdef AB_OTA_UPDATER
	android::sp<IBootControl> module = IBootControl::getService();
	if (module == nullptr) {
		LOGERR("Set_Active_Slot_Checked: can't get the boot control HAL\n");
		return false;
	}
	CommandResult result;
	auto ret = module->setActiveBootSlot(slot == "B" ? 1 : 0,
		[&result](const CommandResult& cb_result) { result = cb_result; });
	if (!ret.isOk() || !result.success) {
		LOGERR("Set_Active_Slot_Checked: setActiveBootSlot(%s) failed: %s\n", slot.c_str(),
			ret.isOk() ? result.errMsg.c_str() : "HAL transaction error");
		return false;
	}
	LOGINFO("Bootloader active slot set to %s\n", slot.c_str());
	// the bootloader has switched: bring recovery's own slot state in line (this
	// only calls the HAL a second time when recovery still showed the old slot)
	Set_Active_Slot(slot);
	return Get_Active_Slot_Display() == slot;
#else
	LOGERR("Set_Active_Slot_Checked: boot slot feature not present\n");
	return false;
#endif
}

bool TWPartitionManager::Get_Snapshot_Cow_Partitions(
		std::vector<AeraSnapshotCowPartition>* partitions,
		bool* safe_to_remove) {
	if (!partitions || !safe_to_remove)
		return false;
	partitions->clear();
	*safe_to_remove = false;
	if (!Get_Super_Status())
		return false;

	const std::string slot_suffix = Get_Active_Slot_Suffix();
	const uint32_t metadata_slot = slot_suffix.empty() ? 0 :
		android::fs_mgr::SlotNumberForSlotSuffix(slot_suffix);
	const std::string super_device = Get_Super_Partition();
	auto builder = MetadataBuilder::New(super_device, metadata_slot);
	if (!builder) {
		LOGERR("Unable to read Super metadata while listing snapshot COW partitions\n");
		return false;
	}

	for (const auto* partition : builder->ListPartitionsInGroup("cow")) {
		const std::string name = partition->name();
		if (name.size() <= 4 || name.compare(name.size() - 4, 4, "-cow") != 0)
			continue;
		partitions->push_back({name, partition->size()});
	}
	std::sort(partitions->begin(), partitions->end(),
		[](const auto& left, const auto& right) { return left.name < right.name; });

	*safe_to_remove = AeraSnapshotStateIdle(this, !partitions->empty());
	return true;
}

// update_engine's recovery fallback: let libsnapshot drop the old update. It keeps
// its own guards and returns false when it will not cancel.
bool TWPartitionManager::Cancel_Pending_Snapshot_Update() {
	auto* metadata = Find_Partition_By_Path("/metadata");
	if (!metadata || !metadata->Mount(false))
		return false;
	auto snapshots = android::snapshot::SnapshotManager::New();
	return snapshots && snapshots->CancelUpdate();
}

bool TWPartitionManager::Remove_Snapshot_Cow_Partitions() {
	std::vector<AeraSnapshotCowPartition> cows;
	bool safe_to_remove = false;
	if (!Get_Snapshot_Cow_Partitions(&cows, &safe_to_remove) ||
		!safe_to_remove) {
		LOGERR("Refusing to remove snapshot COW partitions while an update is active or metadata is unavailable\n");
		return false;
	}
	if (cows.empty()) {
		LOGINFO("No snapshot COW partitions need cleanup\n");
		return true;
	}

	const std::string slot_suffix = Get_Active_Slot_Suffix();
	const uint32_t metadata_slot = slot_suffix.empty() ? 0 :
		android::fs_mgr::SlotNumberForSlotSuffix(slot_suffix);
	const std::string super_device = Get_Super_Partition();
	auto original = android::fs_mgr::ReadMetadata(super_device, metadata_slot);
	if (!original) {
		LOGERR("Unable to preserve Super metadata before snapshot COW cleanup\n");
		return false;
	}
	auto builder = MetadataBuilder::New(*original);
	if (!builder)
		return false;

	for (const auto& cow : cows) {
		auto* partition = builder->FindPartition(cow.name);
		if (!partition || partition->group_name() != "cow" ||
			cow.name.size() <= 4 ||
			cow.name.compare(cow.name.size() - 4, 4, "-cow") != 0) {
			LOGERR("Snapshot COW metadata changed before cleanup; refusing to continue\n");
			return false;
		}
	}

	for (const auto& cow : cows) {
		const std::string mapper = "/dev/block/mapper/" + cow.name;
		struct stat status {};
		if (lstat(mapper.c_str(), &status) == 0 &&
			!DestroyLogicalPartition(cow.name)) {
			LOGERR("Unable to release mapped snapshot COW '%s'\n", cow.name.c_str());
			return false;
		}
		builder->RemovePartition(cow.name);
	}

	auto updated = builder->Export();
	if (!updated)
		return false;
	if (!android::fs_mgr::UpdatePartitionTable(super_device, *updated,
			metadata_slot)) {
		LOGERR("Failed to commit snapshot COW cleanup; restoring Super metadata\n");
		android::fs_mgr::UpdatePartitionTable(super_device, *original,
			metadata_slot);
		return false;
	}

	sync();
	for (const auto& cow : cows)
		LOGINFO("AERA removed snapshot COW partition '%s' (%llu bytes)\n",
			cow.name.c_str(), static_cast<unsigned long long>(cow.bytes));
	return true;
}
