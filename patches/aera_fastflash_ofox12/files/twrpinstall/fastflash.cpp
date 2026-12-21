/* SPDX-License-Identifier: Apache-2.0
 *
 * High-speed A/B ROM flash for OrangeFox.
 *
 * Flow:
 *   1. Review the package (manifest, device codename, full OTA, targets).
 *   2. Handle snapshot state, then rebuild the target slot's Super layout.
 *   3. Write all images in parallel and verify each one by reading it back.
 *   4. Switch the active slot.
 *
 * Safety notes:
 *   - The booted slot is not written, except that its Super partitions are
 *     released when the new ROM does not fit beside it (announced on screen).
 *     After that the old ROM cannot be restored.
 *   - A pending snapshot update is cancelled, with a warning.
 *   - Payload signatures and downgrades are not checked.
 *   - There is no fallback to the normal installer after a destructive step.
 *   - Not used for ADB sideload: those zips always go through the normal installer.
 *
 * Built from AERA (payload pipeline), Khargosh (Super rebuild) and
 * update_engine behaviour (metadata source, snapshot cancel).
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <openssl/sha.h>
#include <ziparchive/zip_archive.h>

#include "update_engine/update_metadata.pb.h"

#include "aeraui/features/update/payload_full_flash.hpp"
#include "aeraui/features/update/payload_inspector.hpp"
#include "aeraui/features/update/payload_otaripper_batch.hpp"
#include "aeraui/features/update/payload_parallel.hpp"
#include "aeraui/features/update/payload_targets.hpp"
#include "aeraui/features/update/payload_workers.hpp"

#include "twcommon.h"
#include "variables.h"
#include "data.hpp"
#include "partitions.hpp"
#include "twrp-functions.hpp"
#include "orangefox.hpp"
#include "gui/gui.hpp"
#include "fastflash.h"

int gui_forceRender(void);  // gui/gui.cpp; declared in gui/pages.hpp

namespace ap = aeraui::payload;

namespace {

std::string g_reason;
void HsWhy(const std::string& why) { g_reason = why; }
void HsSay(const std::string& text) { gui_print("%s\n", text.c_str()); }
void HsWarn(const std::string& text) { gui_print_color("warning", "%s\n", text.c_str()); }
void HsFail(const std::string& what) { gui_print_color("error", "  ERROR: %s\n", what.c_str()); }

// For every failure once the Super rebuild has started: the metadata may have
// changed and the booted slot's partitions may have been released.
void HsNoReboot() {
	HsFail("DO NOT REBOOT. Super may have changed. Flash a known-good ROM from this recovery first.");
}

// The OTA's "pre-device" (META-INF/com/android/metadata) may list several
// codenames separated by commas. True when `device` is one of them.
bool PackageSupportsDevice(const std::string& pre_device, const std::string& device) {
	if (device.empty()) return false;
	size_t start = 0;
	while (start <= pre_device.size()) {
		size_t end = pre_device.find(',', start);
		if (end == std::string::npos) end = pre_device.size();
		const size_t b = pre_device.find_first_not_of(" \t", start);
		const size_t e = pre_device.find_last_not_of(" \t", end == 0 ? 0 : end - 1);
		if (b != std::string::npos && b < end && e != std::string::npos && e >= b &&
		    pre_device.compare(b, e - b + 1, device) == 0)
			return true;
		start = end + 1;
	}
	return false;
}

std::string HsSize(uint64_t bytes) {
	char buf[32];
	if (bytes >= (1ULL << 30))
		snprintf(buf, sizeof(buf), "%.2f GiB", bytes / double(1ULL << 30));
	else
		snprintf(buf, sizeof(buf), "%.0f MiB", bytes / double(1ULL << 20));
	return buf;
}

// boot-chain images an A/B ROM ships (same names on every vendor). any other
// physical partition in the payload is treated as firmware, since those names
// depend on the SoC.
bool IsBootChainPartition(const std::string& name) {
	static const std::set<std::string> boot_chain = {
		"boot", "init_boot", "vendor_boot", "vendor_kernel_boot", "dtbo",
		"recovery", "pvmfw",
	};
	return boot_chain.count(name) > 0 || name == "vbmeta" || name.compare(0, 7, "vbmeta_") == 0;
}

// which slot recovery itself booted from -- that slot must never be written.
// ro.boot.slot_suffix is authoritative (the slot menu can change the
// *bootloader's* active slot without changing what we booted from); fall back
// to the manager's notion of the active slot only if the property is missing.
std::string DetermineBootedSlot() {
	std::string prop = android::base::GetProperty("ro.boot.slot_suffix", "");
	std::string display = PartitionManager.Get_Active_Slot_Display();
	if (prop == "_a" || prop == "_b") {
		std::string from_prop = (prop == "_a") ? "A" : "B";
		if (!display.empty() && display != from_prop)
			LOGINFO("high-speed: active slot display is '%s' but recovery booted from '%s' -- treating '%s' as the booted slot\n",
				display.c_str(), from_prop.c_str(), from_prop.c_str());
		return from_prop;
	}
	if (display == "A" || display == "B")
		return display;
	return "";
}

bool ResolveBlockNode(const std::string& path, std::string* real) {
	char buf[PATH_MAX];
	if (realpath(path.c_str(), buf) == nullptr)
		return false;
	struct stat st;
	if (stat(buf, &st) != 0 || !S_ISBLK(st.st_mode))
		return false;
	*real = buf;
	return true;
}

// what the payload's own manifest says about Super: which partitions are
// logical, and which dynamic group each belongs to (name is bare, size is the
// budget the ROM was built for).
struct DynamicLayout {
	std::set<std::string> logical;
	std::map<std::string, std::string> group_of;
	std::map<std::string, uint64_t> group_size;
	bool has_metadata = false;
};

uint64_t Be64(const uint8_t* p) {
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

bool PreadFully(int fd, uint64_t offset, void* out, size_t len) {
	auto* p = static_cast<uint8_t*>(out);
	while (len) {
		ssize_t n = pread64(fd, p, len, offset);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		p += n; len -= n; offset += n;
	}
	return true;
}

// The payload inspector does not surface the dynamic-partition groups, so read the
// manifest once more. It must hash to exactly what the inspector reviewed.
bool ReadDynamicLayout(const std::string& package, ZipArchiveHandle zip,
                       const std::string& reviewed_manifest_hash, DynamicLayout* layout) {
	ZipEntry64 entry;
	if (FindEntry(zip, "payload.bin", &entry) != 0 || entry.method != kCompressStored) {
		HsWhy("payload.bin is missing or compressed inside the zip");
		return false;
	}
	android::base::unique_fd fd(open(package.c_str(), O_RDONLY | O_CLOEXEC));
	uint8_t header[24];
	if (fd == -1 || !PreadFully(fd.get(), entry.offset, header, sizeof(header)) || memcmp(header, "CrAU", 4) != 0) {
		HsWhy("can't read the payload header");
		return false;
	}
	const uint64_t manifest_size = Be64(header + 12);
	if (manifest_size == 0 || manifest_size > (64ULL << 20)) {
		HsWhy("payload manifest has an unusable size");
		return false;
	}
	std::string bytes(manifest_size, '\0');
	if (!PreadFully(fd.get(), entry.offset + sizeof(header), bytes.data(), bytes.size())) {
		HsWhy("can't read the payload manifest");
		return false;
	}
	uint8_t digest[SHA256_DIGEST_LENGTH];
	SHA256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), digest);
	if (reviewed_manifest_hash.size() != sizeof(digest) ||
	    memcmp(digest, reviewed_manifest_hash.data(), sizeof(digest)) != 0) {
		HsWhy("the payload changed while it was being read");
		return false;
	}
	chromeos_update_engine::DeltaArchiveManifest manifest;
	if (!manifest.ParseFromString(bytes)) {
		HsWhy("can't parse the payload manifest");
		return false;
	}
	if (manifest.has_dynamic_partition_metadata()) {
		layout->has_metadata = true;
		for (const auto& g : manifest.dynamic_partition_metadata().groups()) {
			layout->group_size[g.name()] = g.size();
			for (const auto& n : g.partition_names()) {
				if (layout->group_of.count(n) && layout->group_of[n] != g.name()) {
					HsWhy("'" + n + "' is listed in more than one dynamic group");
					return false;
				}
				layout->group_of[n] = g.name();
				layout->logical.insert(n);
			}
		}
	}
	return true;
}

struct PlanEntry {
	std::string name;
	uint64_t bytes = 0;
	std::string sha256;
	bool is_logical = false;
	bool is_firmware = false;
};

// Runs the OrangeFox pre-ROM-flash script with the same setup the normal A/B
// path gives it (booted slot's system + /vendor mounted, a usable sh, a fresh
// recovery checksum baseline), then puts every mount back.
void RunPreRomFlashScript(const std::string& package) {
	bool system_mount_state = PartitionManager.Is_Mounted_By_Path(PartitionManager.Get_Android_Root_Path());
	bool vendor_mount_state = PartitionManager.Is_Mounted_By_Path("/vendor");
	PartitionManager.Mount_By_Path(PartitionManager.Get_Android_Root_Path(), false);
	PartitionManager.Mount_By_Path("/vendor", false);
	TWFunc::copy_file("/system/bin/sh", "/tmp/sh", 0755);
	mount("/tmp/sh", "/system/bin/sh", "auto", MS_BIND, NULL);

	usleep(32);
	if (TWFunc::Path_Exists(FOX_PRE_ROM_FLASH_SCRIPT))
		TWFunc::RunFoxScript(FOX_PRE_ROM_FLASH_SCRIPT, package);

	TWFunc::IsRecoveryOverwritten(true);

	umount("/system/bin/sh");
	unlink("/tmp/sh");
	if (!vendor_mount_state)
		PartitionManager.UnMount_By_Path("/vendor", false);
	if (!system_mount_state)
		PartitionManager.UnMount_By_Path(PartitionManager.Get_Android_Root_Path(), false);
}

// Live per-image panel on the flash screen. The row count must match the
// tw_hsf_row* texts that apply_aera_fastflash.sh adds to the theme.
constexpr size_t kPanelRows = 12;

// One row, e.g. "system        ----->      60%". The arrow grows while the
// image is written; verification shows its own percentage.
std::string PanelRow(const aeraui::PayloadPartitionProgress& p) {
	constexpr int kArrow = 10;
	const int pct = p.bytes ? static_cast<int>(p.done * 100 / p.bytes) : 0;
	int length = kArrow;
	std::string status;
	switch (p.phase) {
		case aeraui::PayloadPhase::Writing:
			length = pct * kArrow / 100;
			status = std::to_string(pct) + "%";
			break;
		case aeraui::PayloadPhase::Written:   status = "written"; break;
		case aeraui::PayloadPhase::Verifying: status = "check " + std::to_string(pct) + "%"; break;
		case aeraui::PayloadPhase::Verified:  status = "OK"; break;
		case aeraui::PayloadPhase::Failed:    length = 0; status = "FAILED"; break;
		default:                              length = 0; status = "waiting"; break;
	}
	std::string name = p.name.substr(0, 13);
	name.resize(14, ' ');
	std::string arrow = length ? std::string(length - 1, '-') + ">" : std::string();
	arrow.resize(kArrow + 1, ' ');
	return name + arrow + " " + status;
}

// Shows the panel for as long as it exists, so every way out hides it again
// and the full console comes back.
class LivePanel {
 public:
	explicit LivePanel(const std::string& slot) {
		DataManager::SetValue("tw_hsf_title", "Writing to slot " + slot);
		for (size_t i = 0; i < kPanelRows; i++) Set(i, "");
		DataManager::SetValue("tw_hsf_panel", 1);
		gui_forceRender();
	}
	~LivePanel() {
		DataManager::SetValue("tw_hsf_panel", 0);
		gui_forceRender();
	}
	// Images are listed biggest first. If they don't all fit, the last row
	// counts the rest.
	void Show(const aeraui::PayloadFlashProgress& state) {
		const size_t count = state.partitions.size();
		const size_t listed = count > kPanelRows ? kPanelRows - 1 : count;
		for (size_t i = 0; i < listed; i++) Set(i, PanelRow(state.partitions[i]));
		if (listed == count) return;
		size_t ok = 0, failed = 0;
		for (size_t i = listed; i < count; i++) {
			if (state.partitions[i].phase == aeraui::PayloadPhase::Verified) ok++;
			if (state.partitions[i].phase == aeraui::PayloadPhase::Failed) failed++;
		}
		std::string more = "+" + std::to_string(count - listed) + " more: " + std::to_string(ok) + " OK";
		if (failed) more += ", " + std::to_string(failed) + " FAILED";
		Set(listed, more);
	}
 private:
	void Set(size_t row, const std::string& text) {
		if (shown_[row] == text && !text.empty()) return;
		shown_[row] = text;
		DataManager::SetValue("tw_hsf_row" + std::to_string(row), text);
	}
	std::string shown_[kPanelRows];
};

// Reads the shared progress store and drives the GUI progress bar and the live
// panel from one place, so worker threads never touch DataManager.
class ProgressPump {
 public:
	ProgressPump(const ap::FlashProgressStore& store, LivePanel& panel)
		: store_(store), panel_(panel), thread_([this] { Run(); }) {}
	~ProgressPump() { Stop(); }
	void Stop() {
		if (!stopped_.exchange(true) && thread_.joinable()) thread_.join();
	}
 private:
	void Run() {
		int shown = -1;
		for (;;) {
			// read the flag first: one last update happens after Stop()
			const bool last = stopped_;
			const auto state = store_.Read();
			const int pct = ap::OverallProgress(state);
			if (pct != shown) {
				shown = pct;
				DataManager::SetProgress(float(pct) / 100.0f);
			}
			panel_.Show(state);
			if (last) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		}
	}
	const ap::FlashProgressStore& store_;
	LivePanel& panel_;
	std::atomic<bool> stopped_{false};
	std::thread thread_;
};

}  // namespace

HighSpeedResult TryHighSpeedAbInstall(const std::string& package, ZipArchiveHandle zip) {
	if (!DataManager::GetIntValue("tw_high_speed_flash"))
		return HighSpeedResult::kNotApplicable;

	// ADB sideload serves the zip from the PC over USB (FUSE at /sideload), so the link, not the
	// writer, sets the speed. High-speed flash is not used there, whatever the setting is.
	if (package.compare(0, 10, "/sideload/") == 0) {
		LOGINFO("high-speed: ADB sideload package, using the normal installer\n");
		return HighSpeedResult::kNotApplicable;
	}

	ZipEntry64 unused;
	if (FindEntry(zip, "payload_properties.txt", &unused) != 0)
		return HighSpeedResult::kNotApplicable;

	// from here on the toggle is on and this really is an A/B payload zip
	struct QuietDetails {
		QuietDetails() { DataManager::SetValue("tw_quiet_details", 1); }
		~QuietDetails() { DataManager::SetValue("tw_quiet_details", 0); }
	} quiet_details;

	// the option is on, so a missing engine is a broken build, not a reason to quietly
	// use another installer: stop and say so (nothing has been touched yet)
	if (access(ap::OtaripperExecutable(), X_OK) != 0) {
		HsFail("High-speed flash is on, but aera-otaripper is not in this recovery. Nothing was written. Turn the option off to use the normal installer.");
		return HighSpeedResult::kAborted;
	}

	HsSay("High-speed flash");
	HsSay("  Reading payload...");

	// ---- review the package ------------------------------------
	ap::Info info = ap::InspectZip(package);
	if (!info.is_payload || !info.valid) {
		HsFail("package not supported: " + (info.error.empty() ? std::string("unreadable payload") : info.error));
		return HighSpeedResult::kAborted;
	}
	// ---- device check: the package must be built for this device -------
	{
		const std::string device = android::base::GetProperty("ro.product.device", "");
		if (info.device_codename.empty()) {
			HsFail("package not supported: the OTA has no pre-device entry, cannot verify it is for this device ('" + device + "')");
			return HighSpeedResult::kAborted;
		}
		if (!PackageSupportsDevice(info.device_codename, device)) {
			HsFail("package not supported: it is for '" + info.device_codename + "', this device is '" + device + "'. No images written.");
			return HighSpeedResult::kAborted;
		}
		HsSay("  Device check passed: " + device);
	}
	if (info.incremental) {
		HsFail("package not supported: incremental (delta) package, a full OTA is needed");
		return HighSpeedResult::kAborted;
	}
	DynamicLayout layout;
	if (!ReadDynamicLayout(package, zip, info.manifest_hash, &layout)) {
		HsFail("package not supported: " + g_reason);
		return HighSpeedResult::kAborted;
	}

	const bool include_firmware = DataManager::GetIntValue("tw_high_speed_skip_firmware") == 0;
	std::vector<PlanEntry> plan;
	std::vector<std::string> skipped_firmware;
	for (const auto& p : info.partitions) {
		if (!ap::IsPartitionImageName(p.name)) {
			HsFail("package not supported: payload writes the protected partition '" + p.name + "'");
			return HighSpeedResult::kAborted;
		}
		PlanEntry e;
		e.name = p.name;
		e.bytes = p.bytes;
		e.sha256 = p.sha256;
		e.is_logical = layout.logical.count(p.name) > 0;
		e.is_firmware = !e.is_logical && !IsBootChainPartition(p.name);
		if (e.is_firmware && !include_firmware) {
			LOGINFO("high-speed: not flashing firmware partition '%s' (skip-firmware option is checked)\n", p.name.c_str());
			skipped_firmware.push_back(p.name);
			continue;
		}
		if (!p.extractable) {
			HsFail("package not supported: '" + p.name + "': " + p.extraction_error);
			return HighSpeedResult::kAborted;
		}
		plan.push_back(std::move(e));
	}
	if (plan.empty()) {
		HsFail("package not supported: nothing to flash in this package");
		return HighSpeedResult::kAborted;
	}
	// biggest first: the biggest image decides how long the whole write takes
	std::stable_sort(plan.begin(), plan.end(),
		[](const PlanEntry& a, const PlanEntry& b) { return a.bytes > b.bytes; });

	// all logical partitions must sit in ONE dynamic group -- the rebuild
	// handles exactly one -- and that group's declared budget is used
	std::string group_name;
	uint64_t group_size = 0;
	for (const auto& e : plan) {
		if (!e.is_logical) continue;
		const std::string& owner = layout.group_of[e.name];
		if (!group_name.empty() && owner != group_name) {
			HsFail("package not supported: the partitions span more than one dynamic group");
			return HighSpeedResult::kAborted;
		}
		group_name = owner;
	}
	if (!group_name.empty())
		group_size = layout.group_size[group_name];

	{
		uint64_t total = 0;
		size_t firmware_count = 0;
		for (const auto& e : plan) {
			total += e.bytes;
			if (e.is_firmware) firmware_count++;
		}
		HsSay("  Payload: " + std::to_string(plan.size()) + " images, " + HsSize(total));
		if (firmware_count)
			HsSay("  Firmware: " + std::to_string(firmware_count) + " images included, verified from storage");
		else if (!skipped_firmware.empty())
			HsSay("  Firmware: not flashed (" + std::to_string(skipped_firmware.size()) + " skipped)");
	}

	// ---- which slot are we allowed to write? --------------------------
	const std::string booted_slot = DetermineBootedSlot();
	if (booted_slot.empty()) {
		HsFail("can't tell which slot is booted");
		return HighSpeedResult::kAborted;
	}
	const std::string target_slot = (booted_slot == "A") ? "B" : "A";
	const std::string target_suffix = (target_slot == "A") ? "_a" : "_b";
	LOGINFO("high-speed: booted slot %s, writing slot %s\n", booted_slot.c_str(), target_slot.c_str());
	HsSay("  Target: slot " + target_slot + " (booted from " + booted_slot + ")");

	// ---- resolve the target of every image ------------------------
	// physical images go to <name><target slot> (checked against the kernel's
	// PARTNAME, A and B must be different nodes). logical images only get a
	// provisional path here, the real node exists after the Super rebuild.
	std::vector<aeraui::PayloadFlashTarget> targets;
	for (const auto& e : plan) {
		aeraui::PayloadFlashTarget t;
		if (e.is_logical) {
			t.name = e.name;
			t.path = "/dev/block/mapper/" + e.name + target_suffix;
			t.raw = false;
		} else {
			TWPartition* twp = PartitionManager.Find_Partition_By_Path("/" + e.name);
			if (twp && !twp->Is_SlotSelect()) {
				HsFail("'" + e.name + "' is not a slot-select partition on this device");
				return HighSpeedResult::kAborted;
			}
			t = ap::DiscoverRawTarget(e.name, target_slot);
			if (t.path.empty()) {
				HsFail("no safe target for '" + e.name + "': " + t.reason);
				return HighSpeedResult::kAborted;
			}
		}
		targets.push_back(std::move(t));
	}
	std::vector<std::string> names;
	{
		ap::Info plan_info = info;
		plan_info.partitions.clear();
		for (const auto& e : plan)
			for (const auto& p : info.partitions)
				if (p.name == e.name) { plan_info.partitions.push_back(p); break; }
		std::string error;
		if (!ap::PlanFullFlash(plan_info, targets, names, error)) {
			HsFail(error.empty() ? std::string("flash plan rejected") : error);
			return HighSpeedResult::kAborted;
		}
	}
	// the progress store, the claimed fds and the extractor's mapping all index
	// by position, so the plan must come back in exactly the order it went in
	if (names.size() != plan.size() ||
	    !std::equal(names.begin(), names.end(), plan.begin(),
	                [](const std::string& n, const PlanEntry& e) { return n == e.name; })) {
		HsFail("flash plan does not match the reviewed package");
		return HighSpeedResult::kAborted;
	}

	// Snapshot state. A pending update is cancelled through libsnapshot, as
	// update_engine does in recovery; /metadata/ota is never deleted by hand.
	// Leftover COW partitions are removed once the state is clean.
	if (PartitionManager.Get_Super_Status()) {
		PartitionManager.Mount_By_Path("/metadata", false);
		std::vector<TWPartitionManager::AeraSnapshotCowPartition> cows;
		bool safe_to_remove = false;
		if (!PartitionManager.Get_Snapshot_Cow_Partitions(&cows, &safe_to_remove)) {
			HsFail("can't read the Super metadata. No images written.");
			return HighSpeedResult::kAborted;
		}
		if (!safe_to_remove) {
			// as update_engine in recovery: cancel the old update, then overwrite
			HsWarn("  WARNING: cancelling a pending OTA snapshot update. The old system may no longer boot.");
			if (!PartitionManager.Cancel_Pending_Snapshot_Update() ||
			    !PartitionManager.Get_Snapshot_Cow_Partitions(&cows, &safe_to_remove) || !safe_to_remove) {
				HsFail("could not cancel the pending update. No images written.");
				return HighSpeedResult::kAborted;
			}
		}
		if (!cows.empty()) {
			uint64_t cow_bytes = 0;
			for (const auto& c : cows) cow_bytes += c.bytes;
			HsSay("  Removing " + std::to_string(cows.size()) + " leftover snapshot COW partitions (" +
			      HsSize(cow_bytes) + ")");
			if (!PartitionManager.Remove_Snapshot_Cow_Partitions()) {
				HsFail("could not remove the leftover snapshot COW partitions. No images written.");
				return HighSpeedResult::kAborted;
			}
		}
	}

	// the pre-ROM-flash script goes first, before the target slot is touched
	RunPreRomFlashScript(package);

	// ---- Super layout (first change to the partition table) -----------
	// Planned from the booted slot's metadata and committed to the target
	// slot's metadata in one pass.
	std::map<std::string, std::string> mapped_paths;
	{
		std::vector<std::pair<std::string, uint64_t>> logical_sizes;
		for (const auto& e : plan)
			if (e.is_logical) logical_sizes.push_back({e.name, e.bytes});
		if (!logical_sizes.empty())
			HsSay("  Super layout for slot " + target_slot + "...");
		if (!PartitionManager.Rebuild_Logical_Group_For_High_Speed_Flash(target_suffix, logical_sizes,
				group_name, group_size, &mapped_paths)) {
			HsFail("Super layout failed (see the error above). No image data was written.");
			HsNoReboot();
			return HighSpeedResult::kAborted;
		}
	}
	std::set<std::string> seen_nodes;
	for (size_t i = 0; i < plan.size(); i++) {
		if (!plan[i].is_logical) continue;
		auto it = mapped_paths.find(plan[i].name);
		std::string node;
		if (it == mapped_paths.end() || !ResolveBlockNode(it->second, &node)) {
			HsFail("Super layout gave no usable device for '" + plan[i].name + "'");
			HsNoReboot();
			return HighSpeedResult::kAborted;
		}
		if (!seen_nodes.insert(node).second) {
			HsFail("two images map to the same Super device ('" + plan[i].name + "')");
			HsNoReboot();
			return HighSpeedResult::kAborted;
		}
		targets[i].path = node;
	}

	// ---- claim every target exclusively, write, read back --------
	struct Performance {
		Performance() { TWFunc::SetPerformanceMode(true); }
		~Performance() { TWFunc::SetPerformanceMode(false); }
	} performance;

	std::vector<uint64_t> image_sizes;
	std::vector<std::string> image_hashes;
	for (const auto& e : plan) {
		image_sizes.push_back(e.bytes);
		image_hashes.push_back(e.sha256);
	}

	std::vector<android::base::unique_fd> held(plan.size());
	std::set<uint64_t> claimed;
	for (size_t i = 0; i < plan.size(); i++) {
		std::string error;
		held[i].reset(targets[i].raw ? ap::OpenRawTarget(targets[i], image_sizes[i], error)
		                             : ap::OpenDirectBlock(targets[i].path, image_sizes[i], error));
		struct stat st = {};
		if (held[i].get() < 0 || fstat(held[i].get(), &st) != 0 || !claimed.insert(st.st_rdev).second) {
			HsFail("'" + plan[i].name + "': " + (error.empty() ? std::string("invalid or aliased block target") : error));
			HsNoReboot();
			return HighSpeedResult::kAborted;
		}
	}

	const unsigned workers = ap::AvailableWorkers();
	ap::FlashProgressStore progress;
	progress.Begin(names, image_sizes, workers);
	LOGINFO("high-speed: %zu images, %u workers, one aera-otaripper process\n", plan.size(), workers);
	HsSay("  Writing " + std::to_string(plan.size()) + " images...");
	time_t start, stop;
	time(&start);
	std::string error;
	bool writer_started = false;
	std::atomic<size_t> verified_count{0};
	std::vector<std::string> errors(plan.size());
	bool written = false, joined = false;
	{
		LivePanel panel(target_slot);
		ProgressPump pump(progress, panel);
		written = ap::WithValidatedPayload(package, info.manifest_hash, names, error,
			[&](int package_fd, std::string& err) {
				std::vector<ap::DirectTarget> mapping;
				for (size_t i = 0; i < plan.size(); i++)
					mapping.push_back({plan[i].name, held[i].get(), image_sizes[i]});
				return ap::RunOtaripperBatch(package_fd, mapping, info.manifest_hash, workers,
					[&](size_t i, aeraui::PayloadPhase phase, uint64_t done) { progress.Set(i, phase, done); },
					err, writer_started);
			});

		// every writer has exited: read each flushed image back from storage
		// and compare with the manifest, even when another image failed
		const auto state = progress.Read();
		std::vector<size_t> ready;
		for (size_t i = 0; i < plan.size(); i++) {
			if (state.partitions[i].phase == aeraui::PayloadPhase::Written) ready.push_back(i);
			else if (state.partitions[i].phase == aeraui::PayloadPhase::Writing)
				progress.Set(i, aeraui::PayloadPhase::Failed);
		}
		if (!ready.empty())
			HsSay("  Verifying from storage...");
		joined = ready.empty() || ap::RunParallelImages(ready.size(), workers, [&](size_t task) {
			const size_t i = ready[task];
			progress.Set(i, aeraui::PayloadPhase::Verifying);
			const bool ok = ap::VerifyWrittenFd(held[i].get(), image_sizes[i], image_hashes[i], errors[i],
				[&](uint64_t done, uint64_t) { progress.Set(i, aeraui::PayloadPhase::Verifying, done); });
			if (ok) {
				++verified_count;
				progress.Set(i, aeraui::PayloadPhase::Verified, image_sizes[i]);
			} else {
				if (errors[i].empty()) errors[i] = "partition verification failed";
				progress.Set(i, aeraui::PayloadPhase::Failed);
				LOGERR("high-speed: %s: %s\n", plan[i].name.c_str(), errors[i].c_str());
			}
			return true;  // keep checking the other images after a mismatch
		});
		pump.Stop();
	}
	progress.Finish();

	for (size_t i = 0; i < errors.size(); i++) {
		if (errors[i].empty()) continue;
		if (!error.empty()) error += "; ";
		error += plan[i].name + ": " + errors[i];
	}
	if (!joined) error += " (could not start the readback workers)";

	if (!(written && joined && verified_count.load() == plan.size())) {
		std::string detail = error.empty() ? std::string("flash failed") : error;
		if (detail.size() > 240) detail = detail.substr(0, 237) + "...";
		HsFail(detail);
		if (writer_started)
			HsFail("Some images may be incomplete.");
		else
			HsSay("  Nothing was written to the image data.");
		HsNoReboot();
		return HighSpeedResult::kAborted;
	}

	DataManager::SetProgress(1.0f);
	HsSay("  Flushing to storage...");
	for (size_t i = 0; i < held.size(); i++) {
		if (fsync(held[i].get()) != 0) {
			HsFail("can't flush '" + plan[i].name + "' to storage (" + strerror(errno) + ")");
			HsNoReboot();
			return HighSpeedResult::kAborted;
		}
	}
	// release the exclusive claims before anything else touches these nodes
	held.clear();
	sync();

	time(&stop);
	HsSay("  Done in " + std::to_string((int)difftime(stop, start)) + "s, " +
	      std::to_string(verified_count.load()) + " images verified");

	// Switch slots only after every image is written and verified, and report
	// the boot HAL's real result.
	if (!PartitionManager.Set_Active_Slot_Checked(target_slot)) {
		HsFail("all images are written and verified, but the bootloader did not switch to slot " + target_slot +
		       ". Set the active slot to " + target_slot + " (Reboot > slot) before rebooting, or the old slot will be used, which may no longer boot.");
		return HighSpeedResult::kAborted;
	}

	if (android::base::GetBoolProperty("ro.virtual_ab.enabled", false)) {
		PartitionManager.Unlock_Block_Partitions();
		if (!PartitionManager.Prepare_All_Super_Volumes())
			HsWarn("  could not re-map the Super devices; reboot recovery before flashing anything else");
		HsWarn("  Super devices may not mount until recovery is rebooted");
	}

	HsSay("  Active slot is now " + target_slot);
	return HighSpeedResult::kSucceeded;
}
