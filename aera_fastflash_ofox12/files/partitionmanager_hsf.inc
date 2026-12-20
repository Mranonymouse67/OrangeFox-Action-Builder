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
}  // namespace

// The high-speed path is a full payload -- it never has to preserve any
// partition's old size, so instead of growing partitions one at a time
// (which can starve a later partition even when the total would fit --
// exactly what happened flashing a ROM with a bigger product.img: odm
// grew first and left product without enough room, even though the
// group's total budget was fine) this drops every partition in the
// group and re-adds them all at once, sized exactly for what's about to
// be flashed. Same thing update_engine itself does at the start of a
// normal OTA (see PreparePartitionsForUpdate in its own logs).
//
// declared_group_name / declared_group_size come from the payload's own
// manifest (DynamicPartitionMetadata.groups): the name is unsuffixed, the
// size is the budget this ROM was built for. When given, that size is used
// instead of whatever the metadata currently on the device says, so a
// stale or shrunken group budget left by a previous ROM can't make a
// perfectly valid ROM look too big. If the live group's name doesn't match
// the declared one we stop rather than guess. Pass an empty name / 0 to
// keep the old behavior of trusting the live metadata.
bool TWPartitionManager::Rebuild_Logical_Group_For_High_Speed_Flash(
		const std::string& slot_suffix,
		const std::vector<std::pair<std::string, uint64_t>>& partitions,
		const std::string& declared_group_name, uint64_t declared_group_size,
		std::map<std::string, std::string>* mapped_paths) {
	if (mapped_paths)
		mapped_paths->clear();
	if (partitions.empty())
		return true;

	auto snapshots = android::snapshot::SnapshotManager::NewForFirstStageMount();
	if (snapshots && snapshots->GetUpdateState() != android::snapshot::UpdateState::None) {
		LOGINFO("Refusing to rebuild the logical group while a snapshot update is active\n");
		gui_print_color("error", "  ERROR: Super layout: an Android snapshot update is active\n");
		return false;
	}

	const uint32_t metadata_slot = android::fs_mgr::SlotNumberForSlotSuffix(slot_suffix);
	const std::string super_device = Get_Super_Partition();

	auto builder = MetadataBuilder::New(super_device, metadata_slot);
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

	// every partition we're about to flash should already be in one
	// group -- find it off the first one that still exists in the
	// current table
	std::string group_name;
	for (auto& kv : partitions) {
		std::string pname = kv.first + slot_suffix;
		auto existing = builder->FindPartition(pname);
		if (existing) {
			group_name = existing->group_name();
			break;
		}
	}
	if (group_name.empty()) {
		LOGINFO("Couldn't find which group these partitions belong to\n");
		gui_print_color("error", "  ERROR: Super layout: can't tell which group these partitions belong to\n");
		return false;
	}

	auto* group = builder->FindGroup(group_name);
	if (!group) {
		LOGINFO("Group '%s' not found in metadata\n", group_name.c_str());
		gui_print_color("error", "  ERROR: Super layout: group not found in the Super metadata\n");
		return false;
	}
	uint64_t group_max_size = group->maximum_size();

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
	// touch their metadata while they're mapped
	for (auto& kv : partitions)
		DestroyLogicalPartition(kv.first + slot_suffix);

	builder->RemoveGroupAndPartitions(group_name);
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
			auto* p = builder->AddPartition(pname, group_name, 0 /* LP_PARTITION_ATTR_NONE */);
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
		const std::string source_suffix = (slot_suffix == "_b") ? "_a" : "_b";
		bool dropped_any = false;
		builder->RemoveGroupAndPartitions(group_name);
		for (const std::string& g : builder->ListGroups()) {
			if (g.size() <= source_suffix.size() ||
			    g.compare(g.size() - source_suffix.size(), source_suffix.size(), source_suffix) != 0)
				continue;
			for (auto* sp : builder->ListPartitionsInGroup(g))
				DestroyLogicalPartition(sp->name());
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
		gui_print_color("warning", "  Not enough room beside the booted slot: its Super partitions will be overwritten\n");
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


// ---------------------------------------------------------------------------
// OTA snapshot state, same contract as AERA's Get_Snapshot_Cow_Partitions /
// Remove_Snapshot_Cow_Partitions (AERA's own copies live in its
// partitionmanager.cpp, which is not part of this kit -- these are stand-ins
// with the same names and meaning; drop them if your tree already has AERA's).
//
//   returns false          the snapshot state or the Super metadata can't be read
//   *safe_to_remove        true only when libsnapshot reports no update at all
//                          (nothing pending, nothing merging)
//   *partitions            snapshot COW partitions still present in Super
//                          (group "cow" / names ending in "-cow"), name + bytes
// ---------------------------------------------------------------------------
bool TWPartitionManager::Get_Snapshot_Cow_Partitions(
		std::vector<std::pair<std::string, uint64_t>>* partitions, bool* safe_to_remove) {
	if (partitions)
		partitions->clear();
	if (safe_to_remove)
		*safe_to_remove = false;

	auto snapshots = android::snapshot::SnapshotManager::NewForFirstStageMount();
	if (!snapshots) {
		// no libsnapshot: fine on a device without Virtual A/B, unreadable on one with it
		if (android::base::GetBoolProperty("ro.virtual_ab.enabled", false))
			return false;
		if (safe_to_remove)
			*safe_to_remove = true;
		return true;
	}
	const bool clean = snapshots->GetUpdateState() == android::snapshot::UpdateState::None;

	const std::string super_device = Get_Super_Partition();
	std::map<std::string, uint64_t> found;
	for (uint32_t slot = 0; slot < 2; slot++) {
		auto builder = MetadataBuilder::New(super_device, slot);
		if (!builder)
			return false;
		for (const std::string& g : builder->ListGroups()) {
			for (auto* p : builder->ListPartitionsInGroup(g)) {
				const std::string n = p->name();
				const bool cow_name = n.size() > 4 && n.compare(n.size() - 4, 4, "-cow") == 0;
				if (g == "cow" || cow_name)
					found[n] = p->size();
			}
		}
	}
	if (partitions)
		for (const auto& kv : found)
			partitions->push_back(kv);
	if (safe_to_remove)
		*safe_to_remove = clean;
	return true;
}

bool TWPartitionManager::Remove_Snapshot_Cow_Partitions() {
	std::vector<std::pair<std::string, uint64_t>> cows;
	bool safe = false;
	if (!Get_Snapshot_Cow_Partitions(&cows, &safe) || !safe)
		return false;
	if (cows.empty())
		return true;

	const std::string super_device = Get_Super_Partition();
	for (uint32_t slot = 0; slot < 2; slot++) {
		auto builder = MetadataBuilder::New(super_device, slot);
		if (!builder)
			return false;
		bool changed = false;
		for (const auto& c : cows) {
			if (!builder->FindPartition(c.first))
				continue;
			DestroyLogicalPartition(c.first);
			builder->RemovePartition(c.first);
			changed = true;
		}
		for (const std::string& g : builder->ListGroups()) {
			if (g == "cow") {
				builder->RemoveGroupAndPartitions(g);
				changed = true;
			}
		}
		if (!changed)
			continue;
		auto updated = builder->Export();
		if (!updated || !android::fs_mgr::UpdatePartitionTable(super_device, *updated, slot)) {
			LOGINFO("Failed to commit Super metadata after removing snapshot COW partitions\n");
			return false;
		}
	}
	return true;
}
