// cancel_snapshots.inc with stand-ins that follow libsnapshot's rules (Android 12.1, TryCancelUpdate).
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>

struct Phone { int state; std::string booted, source; int active; bool hal = true, metadata = true, vab = true, del = true; int hal_calls = 0; std::string said; } P;

namespace android {
template <typename T> using sp = std::shared_ptr<T>;
namespace base {
std::string GetProperty(const std::string&, const std::string&) { return P.booted; }
bool GetBoolProperty(const std::string&, bool) { return P.vab; }
bool ReadFileToString(const std::string&, std::string* s) { *s = P.source; return !P.source.empty(); }
std::string Trim(const std::string& s) { return s.substr(0, s.find_last_not_of(" \n") + 1); }
}
namespace snapshot {
enum UpdateState { None, Initiated, Unverified, Merging, MergeNeedsReboot, MergeCompleted, MergeFailed, Cancelled };
struct SnapshotManager {
	static std::unique_ptr<SnapshotManager> New() { return std::make_unique<SnapshotManager>(); }
	UpdateState GetUpdateState() { return static_cast<UpdateState>(P.state); }
	bool CancelUpdate() {
		if (P.state > Unverified || (P.state == Unverified && P.booted != P.source)) return false;
		if (!P.del) return false;
		P.state = None; return true;
	}
};
}
}
struct CommandResult { bool success; std::string errMsg; };
struct Ret { bool isOk() const { return true; } };
struct IBootControl {
	static android::sp<IBootControl> getService() { return std::make_shared<IBootControl>(); }
	Ret setActiveBootSlot(int n, std::function<void(const CommandResult&)> cb) { P.hal_calls++; if (P.hal) P.active = n; cb({P.hal, ""}); return {}; }
};
struct TWPartition { bool Mount(bool) { return P.metadata; } };
struct TWPartitionManager {
	TWPartition part;
	TWPartition* Find_Partition_By_Path(const char*) { return &part; }
	void Set_Active_Slot(const std::string&) {}
	bool Cancel_Snapshots();
};
template <typename... A> void gui_print(const char* f, A... a) { char b[300]; snprintf(b, sizeof b, f, a...); P.said += b; }
void gui_print(const char* s) { P.said += s; }
template <typename... A> void gui_print_color(const char*, const char* f, A... a) { gui_print(f, a...); }
#define LOGINFO(...) do { if (false) printf(__VA_ARGS__); } while (0)
#include "../cancel_snapshots.inc"

static void want(const char* name, Phone start, bool ok, int state, int active) {
	P = start; TWPartitionManager m; const bool got = m.Cancel_Snapshots();
	if (got != ok || P.state != state || P.active != active) {
		printf("FAIL %s: ok %d state %d active %d\n%s", name, got, P.state, P.active, P.said.c_str()); exit(1);
	}
	printf("ok   %s\n", name);
}
static Phone phone(int state, const char* booted, const char* source, int active) { Phone p; p.state = state; p.booted = booted; p.source = source; p.active = active; return p; }

int main() {
	want("nothing pending", phone(0, "_a", "", 0), true, 0, 0);
	want("stopped while flashing", phone(1, "_a", "", 0), true, 0, 0);
	want("just flashed, old slot A", phone(2, "_a", "_a", 1), true, 0, 0);
	want("just flashed, old slot B", phone(2, "_b", "_b", 0), true, 0, 1);
	want("new ROM does not start (A to B)", phone(2, "_b", "_a", 1), true, 2, 0);
	want("new ROM does not start (B to A)", phone(2, "_a", "_b", 0), true, 2, 1);
	P = phone(2, "_b", "_a", 1); { TWPartitionManager m; m.Cancel_Snapshots(); } Phone again = P; again.booted = "_a"; again.said = "";
	want("then cancelled from the old slot", again, true, 0, 0);
	for (int s = 3; s <= 7; s++) { want("merging or later: refused", phone(s, "_b", "_a", 1), false, s, 1); if (P.hal_calls) { puts("FAIL: slot touched"); return 1; } }
	want("old slot unknown", phone(2, "_b", "", 1), false, 2, 1);
	Phone p = phone(2, "_a", "_a", 1); p.hal = false; want("slot switch fails", p, false, 2, 1);
	p = phone(2, "_a", "_a", 1); p.metadata = false; want("no /metadata", p, false, 2, 1);
	p = phone(2, "_a", "_a", 1); p.vab = false; want("not Virtual A/B", p, false, 2, 1);
	p = phone(2, "_a", "_a", 1); p.del = false; want("files cannot be deleted", p, false, 2, 0);
	puts("cancel_snapshots: ok");
}
