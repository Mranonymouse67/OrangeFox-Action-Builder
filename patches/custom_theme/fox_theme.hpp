#pragma once
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <string>
#include "../data.hpp"
#include "../partitions.hpp"
#include "../twrp-functions.hpp"
#include "../twcommon.h"
#include "../variables.h"

inline std::string fox_theme_live() { return DataManager::GetSettingsStoragePath() + "/theme/ui.zip"; }
inline std::string fox_theme_default_flag() { return DataManager::GetSettingsStoragePath() + "/theme/use_default"; }
inline bool& fox_theme_skipped() { static bool skip = false; return skip; }

inline bool fox_voldown_held() {
	for (int i = 0; i < 16; i++) {
		int fd = open(("/dev/input/event" + std::to_string(i)).c_str(), O_RDONLY | O_NONBLOCK);
		if (fd < 0) continue;
		unsigned char keys[KEY_MAX / 8 + 1] = {0};
		bool held = ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) >= 0 &&
			(keys[KEY_VOLUMEDOWN / 8] & (1 << (KEY_VOLUMEDOWN % 8)));
		close(fd);
		if (held) return true;
	}
	return false;
}

// The custom theme to load, or "" for the built-in twres.
inline std::string fox_theme_pick(bool boot) {
	if (boot && fox_voldown_held()) fox_theme_skipped() = true;
	if (fox_theme_skipped()) return "";
	if (TWFunc::Path_Exists(fox_theme_live())) return fox_theme_live();
	if (TWFunc::Path_Exists(fox_theme_default_flag())) return "";
	return TWFunc::Path_Exists("/custom_theme/ui.zip") ? "/custom_theme/ui.zip" : "";
}

inline std::string fox_quote(const std::string& s) {
	std::string out = "'";
	for (char c : s) {
		if (c == '\'') out += "'\\''";
		else out += c;
	}
	return out + "'";
}

inline void fox_theme_inspect(const std::string& zip) {
	std::string xml, list;
	const char* png = "/tmp/fox_ctheme_preview.png";
	unlink(png);
	TWFunc::Exec_Cmd("unzip -p " + fox_quote(zip) + " ui.xml", xml);
	TWFunc::Exec_Cmd("unzip -l " + fox_quote(zip), list);
	size_t at = xml.find("<themeversion>");
	bool version = at != std::string::npos && atoi(xml.c_str() + at + 14) == 3;
	if (list.find("preview.png") != std::string::npos)
		TWFunc::Exec_Cmd("unzip -p " + fox_quote(zip) + " preview.png > " + png);
	DataManager::SetValue("fox_ctheme_ok", version ? 1 : 0);
	DataManager::SetValue("fox_ctheme_info1", xml.empty() ? "NOT a theme: ui.xml is missing"
		: version ? "OK: ui.xml and theme version match" : "Wrong theme version for this build");
	DataManager::SetValue("fox_ctheme_info2", list.find("pages/browser.xml") != std::string::npos
		? "OK: has the Network and Browser pages" : "Warning: no Network, Browser or KDE pages");
	DataManager::SetValue("fox_ctheme_info3", list.find("fox_ctheme") != std::string::npos || list.find("pages/customization.xml") != std::string::npos
		? "Broken screen? Hold Vol- while starting" : "Warning: may lack this menu. Vol- skips it");
	static int rev = 0;
	DataManager::SetValue("fox_ctheme_rev", ++rev);
}

// Packs the zip into the recovery image; the built-in twres stays.
inline bool fox_theme_rebuild(const std::string& zip) {
#if (defined(AB_OTA_UPDATER) || defined(FOX_AB_DEVICE)) && !defined(OF_AB_DEVICE_WITH_RECOVERY_PARTITION)
	TWPartition* part = PartitionManager.Find_Partition_By_Path("/boot");
#else
	TWPartition* part = PartitionManager.Find_Partition_By_Path("/recovery");
#endif
	if (!part) return false;
	const std::string store = DataManager::GetSettingsStoragePath();
	const std::string backup = store + "/Fox/recovery-before-theme.img";
	TWFunc::Recursive_Mkdir(store + "/Fox");
	gui_print("Backing up to %s\n", backup.c_str());
	if (TWFunc::Exec_Cmd("dd if=" + fox_quote(part->Actual_Block_Device) + " of=" + fox_quote(backup) + " bs=1048576") != 0)
		return false;
	if (!TWFunc::Unpack_Image("/recovery")) return false;
	const std::string dir = Fox_ramdisk_dir + "/custom_theme";
	TWFunc::Recursive_Mkdir(dir);
	if (TWFunc::Exec_Cmd("cp -f " + fox_quote(zip) + " " + fox_quote(dir + "/ui.zip")) != 0) return false;
	TWFunc::Exec_Cmd("touch /tmp/fox_theme_guard");
	bool ok = TWFunc::Repack_Image("/recovery");
	unlink("/tmp/fox_theme_guard");
	if (ok) {
		unlink(fox_theme_live().c_str());
		unlink(fox_theme_default_flag().c_str());
		fox_theme_skipped() = false;
		gui_print("Done. Reboot recovery to see the theme.\n");
	}
	return ok;
}
