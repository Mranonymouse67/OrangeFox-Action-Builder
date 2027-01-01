// Helpers of patches/fixes. See patches/fixes/README.md
#include "fox_fixes.hpp"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <vector>

#include "data.hpp"
#include "gui/gui.hpp"
#include "partitions.hpp"
#include "twcommon.h"
#include "twrp-functions.hpp"
#include "twrpRepacker.hpp"
#include "variables.h"

static bool starts(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }

static std::string link_of(const std::string& path) {
	char to[PATH_MAX];
	const ssize_t n = readlink(path.c_str(), to, sizeof(to) - 1);
	return n > 0 ? std::string(to, n) : "";
}

static bool in_data(const std::string& path) {
	return path == "/data" || starts(path, "/data/") || path == "/sdcard" || starts(path, "/sdcard/");
}

void fox_unmount_below(const std::string& prefix) {
	std::vector<std::string> points;
	std::ifstream mounts("/proc/self/mounts");
	std::string line, device, point;
	while (std::getline(mounts, line)) {
		std::istringstream words(line);
		if (words >> device >> point && starts(point, prefix)) points.push_back(point);
	}
	for (auto p = points.rbegin(); p != points.rend(); ++p)
		if (umount2(p->c_str(), 0) != 0 && umount2(p->c_str(), MNT_DETACH) != 0)
			LOGINFO("fixes: cannot unmount %s: %s\n", p->c_str(), strerror(errno));
}

// What keeps /data busy in this process, or "". device: "major:minor" of /data, for other mount namespaces.
static std::string holds_data(const std::string& proc, const std::string& device, const std::string& our_ns) {
	for (const char* name : {"/cwd", "/root", "/exe"}) {
		const std::string to = link_of(proc + name);
		if (in_data(to)) return to;
	}
	if (DIR* d = opendir((proc + "/fd").c_str())) {
		std::string found;
		while (dirent* e = readdir(d)) {
			const std::string to = link_of(proc + "/fd/" + e->d_name);
			if (in_data(to)) {
				found = to;
				break;
			}
		}
		closedir(d);
		if (!found.empty()) return found;
	}
	// a sandbox has its own mounts of /data, which an unmount here does not reach
	if (!device.empty() && link_of(proc + "/ns/mnt") != our_ns) {
		std::ifstream info(proc + "/mountinfo");
		std::string line;
		while (std::getline(info, line))
			if (line.find(" " + device + " ") != std::string::npos) return "its own mount of /data";
	}
	return "";
}

static std::vector<pid_t> data_users(const std::string& device, bool tell) {
	std::vector<pid_t> out;
	const std::string our_ns = link_of("/proc/self/ns/mnt");
	DIR* d = opendir("/proc");
	if (!d) return out;
	while (dirent* e = readdir(d)) {
		const pid_t pid = atoi(e->d_name);
		if (pid <= 1) continue;
		const std::string proc = std::string("/proc/") + e->d_name;
		const std::string why = holds_data(proc, device, our_ns);
		if (why.empty()) continue;
		const std::string exe = link_of(proc + "/exe");
		const std::string base = exe.substr(exe.find_last_of('/') + 1);
		// Programs of the recovery itself stay; a shell (terminal, adb shell) that sits in /data does not
		const bool shell = base == "sh" || base == "bash" || base == "busybox" || base == "toybox";
		const bool ours = pid == getpid() || base == "adbd" || base == "recovery" ||
			(!shell && our_ns == link_of(proc + "/ns/mnt") &&
			 (starts(exe, "/system/") || starts(exe, "/vendor/") || starts(exe, "/sbin/")));
		if (tell) LOGINFO("fixes: %s (%d) uses %s%s\n", exe.c_str(), pid, why.c_str(), ours ? ", left alone" : "");
		if (!ours) out.push_back(pid);
	}
	closedir(d);
	return out;
}

void fox_release_data(bool format) {
	fox_scan_stop = true;
	for (int i = 0; i < 100 && fox_scans_running > 0; i++) usleep(50000);
	if (fox_scans_running > 0) LOGINFO("fixes: the size scan of /data did not stop\n");
	fox_scan_stop = false;
	if (!format) return;

	std::string device;
	struct stat root, data;
	if (stat("/", &root) == 0 && stat("/data", &data) == 0 && root.st_dev != data.st_dev)
		device = std::to_string(major(data.st_dev)) + ":" + std::to_string(minor(data.st_dev));
	for (int sig : {SIGTERM, SIGKILL}) {
		const std::vector<pid_t> users = data_users(device, sig == SIGTERM);
		if (users.empty()) break;
		for (pid_t pid : users) kill(pid, sig);
		for (int i = 0; i < 30 && !data_users(device, false).empty(); i++) usleep(100000);
	}
	fox_unmount_below("/data/");
}

void fox_mount_storage(const std::string& folder) {
	std::string root = TWFunc::Get_Root_Path(folder);
	if (root != "/sdcard" && root != "/external_sd" && root != "/sdcard1" && root != "/usb_otg" && root != "/virtual_sd")
		return;
	struct stat top, here;
	if (stat("/", &top) != 0 || stat(root.c_str(), &here) != 0 || top.st_dev != here.st_dev)
		return;		// already mounted
	TWPartition* part = PartitionManager.Find_Partition_By_Path(root);
	if (!part) return;
	if (root == "/sdcard" && part->Is_Encrypted && !part->Is_Decrypted) return;
	if (part->Is_Mounted() && root == "/sdcard")
		part->Bind_Mount(false);	// /data is there, only the link to its media folder is not
	else if (!part->Mount(false))
		LOGINFO("fixes: %s cannot be mounted (no card, or not ready)\n", root.c_str());
}

void fox_reflash_recovery() {
#ifdef AB_OTA_UPDATER
	if (!DataManager::GetIntValue(TW_AUTO_REFLASHTWRP_VAR)) {
		gui_print("Reflash OrangeFox is off: the new slot keeps the ROM's recovery.\n");
		return;
	}
	TWPartition* part = PartitionManager.Find_Partition_By_Path("/recovery");
	if (!part || !part->Is_SlotSelect()) {
		// no recovery partition of its own: the old way
		if (TWFunc::IsRecoveryOverwritten()) {
			twrpRepacker repacker;
			repacker.Flash_Current_Twrp();
			TWFunc::IsRecoveryOverwritten(true);
		}
		return;
	}
	// The sums are followed by the file name, so only their first 64 characters count
	auto same = [part](bool* read) {
		const auto sums = PartitionManager.Get_Partition_Checksums(part);
		*read = sums.first.size() >= 64 && sums.second.size() >= 64;
		return *read && sums.first.compare(0, 64, sums.second, 0, 64) == 0;
	};
	bool read = false;
	if (same(&read)) {
		gui_print("OrangeFox is already in both slots.\n");
		return;
	}
	gui_print("Reflashing OrangeFox to the new slot...\n");
	twrpRepacker repacker;
	for (int i = 0; i < 2; i++) {
		if (repacker.Flash_Current_Twrp() && same(&read)) {
			gui_print("OrangeFox reflashed and checked.\n");
			TWFunc::IsRecoveryOverwritten(true);
			return;
		}
		usleep(500000);
	}
	gui_print_color("error", "OrangeFox could NOT be reflashed. Before you reboot, flash its image to recovery by hand.\n");
#endif
}
