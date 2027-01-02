// cancel_snapshots.inc on a fake /metadata, with stand-ins that follow libsnapshot's rules in recovery (Android 12.1).
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
namespace fs = std::filesystem;
static const std::string M = FOX_METADATA;
struct { bool mount = true, vab = true, unmap = true; int merge_status = 2; } P;

static std::string get(const std::string& f) { std::ifstream i(f); return {std::istreambuf_iterator<char>(i), {}}; }
static void put(const std::string& f, const std::string& s) { fs::create_directories(fs::path(f).parent_path()); std::ofstream(f) << s; }

namespace android {
namespace base {
bool GetBoolProperty(const std::string&, bool) { return P.vab; }
bool WriteStringToFile(const std::string& s, const std::string& f) { std::ofstream o(f); o << s; return o.good(); }
}
namespace snapshot {
enum UpdateState { None, Initiated, Unverified, Merging, MergeNeedsReboot, MergeCompleted, MergeFailed, Cancelled };
struct SnapshotUpdateStatus {
	UpdateState s = None;
	void set_state(UpdateState v) { s = v; }
	bool SerializeToString(std::string* o) { *o = std::to_string(s); return true; }
};
struct SnapshotManager {
	static std::unique_ptr<SnapshotManager> New() { return std::make_unique<SnapshotManager>(); }
	UpdateState GetUpdateState() { const auto s = get(M + "/ota/state"); return s.empty() ? None : static_cast<UpdateState>(atoi(s.c_str())); }
	bool CancelUpdate() {
		const auto s = GetUpdateState();
		if (s == None) return true;
		if (s > Unverified || (s == Unverified && get(M + "/ota/snapshot-boot") != "_a")) return false;
		if (!fs::is_directory(M + "/ota/snapshots")) return false;                       // ListSnapshots
		if (fs::exists(M + "/gsi/ota") && !fs::is_empty(M + "/gsi/ota")) return false;   // images in /data
		put(M + "/ota/state", "0"); P.merge_status = 0; return true;
	}
};
}
}
struct TWFunc { static bool Path_Exists(const std::string& p) { return fs::exists(p); }
static int removeDir(const std::string path, bool keep) {
	if (!fs::is_directory(path)) return -1;
	for (auto& e : fs::directory_iterator(path)) fs::remove_all(e);
	if (!keep) fs::remove(path);
	return 0;
} };
struct TWPartition { bool Mount(bool) { return P.mount; } };
struct TWPartitionManager {
	TWPartition part;
	TWPartition* Find_Partition_By_Path(const char*) { return &part; }
	bool Unmap_Super_Devices() { return P.unmap; }
	bool Cancel_Snapshots();
};
void fox_unmount_below(const std::string&) {}
#define gui_print(...) do { if (false) printf(__VA_ARGS__); } while (0)
#define gui_print_color(c, ...) do { if (false) printf(__VA_ARGS__); } while (0)
#define LOGINFO(...) do { if (false) printf(__VA_ARGS__); } while (0)
#include "../cancel_snapshots.inc"

static void fake(int state) {
	fs::remove_all(M); P = {};
	put(M + "/ota/state", std::to_string(state));
	put(M + "/ota/snapshot-boot", "_b");
	put(M + "/ota/snapshots/system_b", "x");
	put(M + "/gsi/ota/lp_metadata", "x");
	put(M + "/gsi/test/rom/lp_metadata", "other ROM");   // BootDeck
	put(M + "/vold/metadata_encryption/key", "key");
}
static void want(const std::string& name, bool ok, bool cleared) {
	const std::string before = get(M + "/ota/state");
	TWPartitionManager m;
	const bool got = m.Cancel_Snapshots();
	const bool others = get(M + "/gsi/test/rom/lp_metadata") == "other ROM" && get(M + "/vold/metadata_encryption/key") == "key";
	const bool state = cleared ? get(M + "/ota/state") == "0" && P.merge_status == 0 && !fs::exists(M + "/ota/snapshot-boot") : get(M + "/ota/state") == before;
	if (got != ok || !others || !state) { printf("FAIL %s: ok %d, others %d, state %d\n", name.c_str(), got, others, state); exit(1); }
	printf("ok   %s\n", name.c_str());
}

int main() {
	for (int s = 1; s <= 7; s++) { fake(s); want("state " + std::to_string(s) + " cleared, the rest of /metadata kept", true, true); }
	fake(3); P.unmap = false; want("partitions still in use", true, true);
	fake(3); fs::remove_all(M + "/gsi/ota"); want("no images in /data", true, true);
	fake(0); want("nothing pending: untouched", true, false);
	if (!fs::exists(M + "/ota/snapshots/system_b")) { puts("FAIL: deleted without a pending update"); return 1; }
	fake(3); P.mount = false; want("no /metadata: untouched", false, false);
	fake(3); P.vab = false; want("not Virtual A/B: untouched", false, false);
	fake(3); fs::remove_all(M + "/ota/snapshots"); want("no snapshots folder", true, true);
	puts("cancel_snapshots: ok");
}
