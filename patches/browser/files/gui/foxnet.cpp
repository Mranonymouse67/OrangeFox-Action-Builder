/*
	Wi-Fi settings and KDE Connect for OrangeFox, drawn as native theme lists.

	This file is free software: you can redistribute it and/or modify it under
	the terms of the GNU General Public License as published by the Free
	Software Foundation, either version 3 of the License, or (at your option)
	any later version.
*/
#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <mutex>
#include <poll.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

extern "C" {
#include "../twcommon.h"
}
#include "minuitwrp/minui.h"
#include "rapidxml.hpp"
#include "objects.hpp"
#include "pages.hpp"
#include "gui.hpp"
#include "browser/foxnet.hpp"
#include "browser/kde_spawn.hpp"
#include "browser/wifi.hpp"

namespace {
std::recursive_mutex net_lock;
// Page changes happen after net_lock is released: they take the browser's lock.
std::string next_page;

long long Now() {
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

void Go(const char* page) { next_page = page; }

void GoNow() {
	std::string page;
	{
		std::lock_guard<std::recursive_mutex> lock(net_lock);
		page.swap(next_page);
	}
	if (!page.empty()) gui_changePage(page);
}

void SetText(const char* name, const std::string& value) {
	if (DataManager::GetStrValue(name) != value) DataManager::SetValue(name, value);
}

// ---- Wi-Fi ----
struct Saved {
	std::string password, mode;
};

struct Wifi {
	std::thread worker;
	std::atomic<bool> busy{false};
	std::string selected;
	bool selected_secure = false;
	bool auto_connect = false;
	std::map<std::string, std::string> mode;  // MAC mode picked in this session
} wifi;

void RunWifi(const char* command) {
	if (wifi.busy) return;
	if (wifi.worker.joinable()) wifi.worker.join();
	wifi.busy = true;
	const std::string arg = command;
	wifi.worker = std::thread([arg] {
		const pid_t pid = fork();
		if (pid == 0) {
			execl("/system/bin/sh", "sh", foxwifi::kScript, arg.c_str(), nullptr);
			_exit(127);
		}
		if (pid > 0) waitpid(pid, nullptr, 0);
		wifi.busy = false;
	});
}

bool WifiOn() { return !access((std::string(foxwifi::kDir) + "/scan").c_str(), F_OK); }

// Saved networks, keyed by SSID.
std::map<std::string, Saved> SavedNetworks() {
	std::map<std::string, Saved> result;
	std::ifstream in(foxwifi::ReadLine("store"));
	std::string line;
	while (std::getline(in, line)) {
		const size_t a = line.find('\t'), b = line.rfind('\t');
		if (a == std::string::npos || a == b) continue;
		std::string name;
		for (size_t i = 0; i + 1 < a; i += 2)
			name += static_cast<char>(foxwifi::HexValue(line[i]) * 16 + foxwifi::HexValue(line[i + 1]));
		result[name] = {line.substr(a + 1, b - a - 1), line.substr(b + 1)};
	}
	return result;
}

std::string ConnectedName() {
	if (foxwifi::ReadLine("ip").empty()) return "";
	const std::string hex = foxwifi::ReadLine("hex");
	std::string name;
	for (size_t i = 0; i + 1 < hex.size(); i += 2)
		name += static_cast<char>(foxwifi::HexValue(hex[i]) * 16 + foxwifi::HexValue(hex[i + 1]));
	return name;
}

std::string MacMode(const std::string& ssid) {
	if (wifi.mode.count(ssid)) return wifi.mode[ssid];
	const auto saved = SavedNetworks();
	const auto it = saved.find(ssid);
	return it == saved.end() || it->second.mode.empty() ? "random" : it->second.mode;
}

void Connect(const std::string& password) {
	if (wifi.busy || wifi.selected.empty()) return;
	if (foxwifi::WriteRequest(wifi.selected, password, MacMode(wifi.selected))) RunWifi("connect");
}

void Forget(const std::string& ssid) {
	if (wifi.busy) return;
	wifi.mode.erase(ssid);
	if (foxwifi::WriteRequest(ssid, "", "")) RunWifi("forget");
}

void ToggleWifi() {
	if (wifi.busy) return;
	wifi.auto_connect = !WifiOn();
	RunWifi(WifiOn() ? "off" : "on");
}

std::string Strength(int dbm) {
	return dbm >= -55 ? "Excellent" : dbm >= -67 ? "Good" : dbm >= -75 ? "Fair" : "Weak";
}

void AskPassword() {
	DataManager::SetValue("fox_wifi_name", wifi.selected);
	DataManager::SetValue("fox_wifi_pass", "");
	Go("browser_wifi_pass");
}

// ---- KDE Connect ----
const char* const kDaemon = "/system/bin/foxkdc";

struct Kde {
	bool wanted = false;
	pid_t pid = -1;
	int channel = -1, state = -1, files = -1;
	long long retry_at = 0;
	std::string input, path, status, transfer;
	std::string device, ask_code, ask_name;
	bool paired = false;
	std::string browse = "/sdcard";
} kde;

// True when path sits on real storage rather than the RAM disk.
bool OnStorage(const char* path) {
	struct stat root, st;
	return !stat("/", &root) && !stat(path, &st) && root.st_dev != st.st_dev;
}

// Opens (creating) a folder and gives it to the daemon's user. -1 if not writable.
int OwnDir(const std::string& path, uid_t uid, gid_t gid, mode_t mode) {
	for (size_t at = path.find('/', 1);; at = path.find('/', at + 1)) {
		mkdir(path.substr(0, at).c_str(), 0775);
		if (at == std::string::npos) break;
	}
	const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return -1;
	const int test = openat(fd, ".fox-write-test", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (test >= 0) {
		close(test);
		unlinkat(fd, ".fox-write-test", 0);
		if (!fchown(fd, uid, gid) && !fchmod(fd, mode)) return fd;
	}
	close(fd);
	return -1;
}

void CloseDirs() {
	if (kde.state >= 0) close(kde.state);
	if (kde.files >= 0) close(kde.files);
	kde.state = kde.files = -1;
}

bool OpenDirs() {
	using namespace foxkde;
	kde.files = -1;
	const std::pair<const char*, const char*> places[] = {
	    {"/sdcard", "/sdcard/KDEConnect"}, {"/virtual_sd", "/virtual_sd/KDEConnect"},
	    {nullptr, "/tmp/foxkdc/files"}};
	for (const auto& place : places) {
		if (place.first && !OnStorage(place.first)) continue;
		kde.files = OwnDir(place.second, kUid, kMedia, 02770);
		if (kde.files >= 0) {
			kde.path = place.second;
			break;
		}
	}
	// keys and paired devices: on /data, out of reach of Android apps
	kde.state = OnStorage("/data") ? OwnDir("/data/recovery/foxkdc", kUid, kUid, 0700) : -1;
	if (kde.state < 0) kde.state = OwnDir("/tmp/foxkdc/state", kUid, kUid, 0700);
	return kde.files >= 0 && kde.state >= 0;
}

void RemovePartFiles() {
	DIR* d = fdopendir(dup(kde.files));
	if (!d) return;
	rewinddir(d);
	while (dirent* e = readdir(d))
		if (!strncmp(e->d_name, ".foxkdc-", 8)) unlinkat(kde.files, e->d_name, 0);
	closedir(d);
}

void StopKde() {
	if (kde.pid < 0) return;
	foxkde::Command(kde.channel, "quit");
	close(kde.channel);
	bool gone = false;
	for (int i = 0; i < 25 && !(gone = waitpid(kde.pid, nullptr, WNOHANG) == kde.pid); i++) usleep(20000);
	if (!gone) {
		kill(kde.pid, SIGKILL);
		waitpid(kde.pid, nullptr, 0);
	}
	if (kde.files >= 0) RemovePartFiles();
	CloseDirs();
	kde.pid = kde.channel = -1;
	kde.device.clear();
	kde.ask_code.clear();
	kde.input.clear();
	kde.paired = false;
}

void StartKde() {
	if (!OpenDirs()) {
		kde.status = "No writable folder";
		CloseDirs();
		return;
	}
	RemovePartFiles();
	kde.pid = foxkde::Spawn(kDaemon, kde.state, kde.files, {"--sandbox", "--iface", "wlan0"}, &kde.channel);
	if (kde.pid < 0) {
		kde.status = "Could not start";
		CloseDirs();
		return;
	}
	kde.status = "Starting";
}

void KdeEvent(const std::vector<std::string>& e) {
	const std::string& kind = e[0];
	const size_t n = e.size();
	if (kind == "ready") {
		kde.status = "Visible as OrangeFox";
	} else if (kind == "device" && n >= 4) {
		kde.paired = e[2] == "paired";
		kde.device = e[3];
	} else if (kind == "pair-request" && n >= 4) {
		kde.ask_code = e[2];
		kde.ask_name = e[3];
		DataManager::Vibrate("tw_button_vibrate");
		gui_print("KDE Connect: %s wants to pair, code %s\n", e[3].c_str(), e[2].c_str());
		const std::string page = PageManager::GetCurrentPage();
		for (const char* idle : {"main", "advanced", "netmanager", "browser", "browser_wifi",
		                         "browser_wifi_net", "fox_kde_send"})
			if (page == idle) Go("fox_kde");
	} else if (kind == "paired" && n >= 3) {
		kde.paired = true;
		kde.device = e[2];
		kde.ask_code.clear();
	} else if (kind == "unpaired") {
		kde.paired = false;
		kde.ask_code.clear();
	} else if (kind == "gone") {
		kde.device.clear();
		kde.ask_code.clear();
		kde.paired = false;
	} else if (kind == "receiving" && n >= 3) {
		kde.transfer = "Receiving " + e[1] + "  " + e[2] + "%";
	} else if (kind == "sending" && n >= 3) {
		kde.transfer = "Sending " + e[1] + "  " + e[2] + "%";
	} else if (kind == "sent" && n >= 2) {
		kde.transfer = "Sent " + e[1];
	} else if (kind == "received" && n >= 2) {
		const std::string name = e[1].substr(e[1].find_last_of('/') + 1);
		foxkde::ShareFile(kde.files, name);
		kde.transfer = "Received " + name;
		gui_print("KDE Connect: saved %s/%s\n", kde.path.c_str(), name.c_str());
	} else if (kind == "error" && n >= 2) {
		kde.transfer = e[1];
		if (e[1] == "pairing timed out") kde.ask_code.clear();
		LOGINFO("foxkdc: %s\n", e[1].c_str());
	} else {
		LOGINFO("foxkdc: %s\n", kind.c_str());
	}
}

void PollKde() {
	if (kde.pid < 0) return;
	pollfd p = {kde.channel, POLLIN, 0};
	for (int i = 0; i < 32 && poll(&p, 1, 0) > 0; i++) {
		char data[1024];
		const ssize_t n = read(kde.channel, data, sizeof(data));
		if (n <= 0) {
			StopKde();
			kde.status = "Stopped. See /tmp/recovery.log";
			kde.retry_at = Now() + 10000;
			return;
		}
		kde.input.append(data, n);
		size_t end;
		while ((end = kde.input.find('\n')) != std::string::npos) {
			std::vector<std::string> fields(1);
			for (char c : kde.input.substr(0, end))
				if (c == '\t') fields.emplace_back();
				else fields.back() += c;
			kde.input.erase(0, end + 1);
			KdeEvent(fields);
		}
		if (kde.input.size() > 65536) kde.input.clear();
	}
}

void SendFile(const std::string& path) {
	const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	std::string name = path.substr(path.find_last_of('/') + 1);
	for (char& c : name)
		if (static_cast<unsigned char>(c) < 32) c = '_';
	if (kde.pid < 0 || fd < 0 || !foxkde::Command(kde.channel, "sendfd " + name, fd))
		kde.transfer = "Could not send " + name;
	if (fd >= 0) close(fd);
}

std::string KdeSummary() {
	if (access(kDaemon, X_OK)) return "Not included in this build";
	if (!kde.wanted) return "Off";
	if (!foxnet::WifiUp()) return "Waiting for Wi-Fi";
	if (kde.pid < 0) return kde.status;
	if (!kde.ask_code.empty()) return "Pairing request, open to answer";
	if (!kde.transfer.empty()) return kde.transfer;
	if (!kde.device.empty()) return (kde.paired ? "Connected to " : "Found ") + kde.device;
	return kde.status;
}

// ---- list contents ----
enum ListType { kWifiList, kWifiNet, kKdeList, kFileList };
enum Icon { kNoIcon, kOn, kOff };

void Add(std::vector<FoxRow>& rows, const std::string& text, std::function<void()> tap = nullptr,
         int icon = kNoIcon) {
	rows.push_back({text, icon, tap});
}

void BuildWifi(std::vector<FoxRow>& rows) {
	if (access(foxwifi::kScript, F_OK)) return Add(rows, "Wi-Fi is not included in this build");
	const bool on = WifiOn();
	Add(rows, "Wi-Fi", ToggleWifi, on ? kOn : kOff);
	Add(rows, wifi.busy && !on ? "Turning on..." : foxnet::WifiText());
	if (!on) return;
	Add(rows, wifi.busy ? "Working..." : "Scan again", [] { RunWifi("scan"); });
	Add(rows, "Add hidden network", [] {
		DataManager::SetValue("fox_wifi_ssid", "");
		Go("browser_wifi_ssid");
	});
	auto saved = SavedNetworks();
	const std::string connected = ConnectedName();
	auto tap_net = [](const std::string& ssid, bool secure) {
		return [ssid, secure] {
			wifi.selected = ssid;
			wifi.selected_secure = secure;
			Go("browser_wifi_net");
		};
	};
	for (const auto& net : foxwifi::Scan()) {
		const std::string what = net.ssid == connected ? "Connected" : saved.count(net.ssid) ? "Saved"
		                         : net.secure ? "Secured" : "Open";
		Add(rows, net.ssid + "  -  " + what + ", " + Strength(net.signal), tap_net(net.ssid, net.secure));
		saved.erase(net.ssid);
	}
	for (const auto& net : saved)
		Add(rows, net.first + "  -  Saved, out of range", tap_net(net.first, !net.second.password.empty()));
}

void BuildWifiNet(std::vector<FoxRow>& rows) {
	const std::string ssid = wifi.selected;
	const auto saved = SavedNetworks();
	const bool known = saved.count(ssid);
	const bool connected = ssid == ConnectedName();
	const bool secure = wifi.selected_secure;
	Add(rows, ssid);
	Add(rows, wifi.busy || !foxwifi::ReadLine("status").compare(0, 6, "Error:") ? foxwifi::ReadLine("status")
	          : connected ? "Connected" : known ? "Saved, not connected" : "Not connected");
	for (const auto& net : foxwifi::Scan())
		if (net.ssid == ssid)
			Add(rows, std::string("Security: ") + (net.secure ? "WPA2 / WPA3" : "None") + ",  signal " +
			              std::to_string(net.signal) + " dBm");
	if (connected) {
		Add(rows, "IP: " + foxwifi::ReadLine("ip") + "   Gateway: " + foxwifi::ReadLine("gw"));
		std::ifstream in("/sys/class/net/wlan0/address");
		std::string mac;
		std::getline(in, mac);
		Add(rows, "MAC in use: " + mac);
		Add(rows, "Disconnect", [] { RunWifi("disconnect"); });
	} else {
		Add(rows, "Connect", [secure, known] {
			if (secure && !known) AskPassword();
			else Connect("");
		});
	}
	if (secure) Add(rows, known ? "Change password" : "Enter password", AskPassword);
	const std::string mode = MacMode(ssid);
	Add(rows, std::string("Privacy: ") + (mode == "device" ? "device MAC" : mode == "new" ? "new MAC every time"
	                                      : "random MAC for this network"),
	    [ssid, mode, connected] {
		    if (wifi.busy) return;
		    wifi.mode[ssid] = mode == "random" ? "new" : mode == "new" ? "device" : "random";
		    if (connected) Connect("");  // applies at once, as on Android
	    });
	if (known)
		Add(rows, "Forget network", [ssid] {
			Forget(ssid);
			Go("browser_wifi");
		});
}

void BuildKde(std::vector<FoxRow>& rows) {
	if (access(kDaemon, X_OK)) return Add(rows, "KDE Connect is not included in this build");
	Add(rows, "KDE Connect", [] {
		kde.wanted = !kde.wanted;
		kde.retry_at = 0;
		kde.transfer.clear();
		if (!kde.wanted) StopKde();
	}, kde.wanted ? kOn : kOff);
	Add(rows, "Wi-Fi", ToggleWifi, WifiOn() ? kOn : kOff);
	Add(rows, "Wi-Fi settings: " + foxnet::WifiText(), [] { Go("browser_wifi"); });
	Add(rows, KdeSummary());
	if (!kde.ask_code.empty()) {
		Add(rows, kde.ask_name + " wants to pair. Code " + kde.ask_code);
		Add(rows, "Accept, the codes match", [] {
			foxkde::Command(kde.channel, "accept");
			kde.ask_code.clear();
		});
		Add(rows, "Reject", [] {
			foxkde::Command(kde.channel, "reject");
			kde.ask_code.clear();
		});
	}
	if (kde.pid < 0) return;
	if (kde.paired && !kde.device.empty()) {
		Add(rows, "Send a file to " + kde.device, [] { Go("fox_kde_send"); });
		Add(rows, "Unpair", [] { foxkde::Command(kde.channel, "unpair"); });
	} else if (kde.ask_code.empty()) {
		Add(rows, "Pair from KDE Connect on the other device");
	}
	Add(rows, "Files are saved in " + kde.path);
	if (!kde.path.compare(0, 5, "/tmp/")) Add(rows, "That folder is in RAM and is lost on reboot");
}

void BuildFiles(std::vector<FoxRow>& rows) {
	if (kde.browse != "/")
		Add(rows, "..  up one folder", [] {
			const size_t at = kde.browse.find_last_of('/');
			kde.browse = at ? kde.browse.substr(0, at) : "/";
		});
	std::vector<std::string> folders, files;
	if (DIR* d = opendir(kde.browse.c_str())) {
		while (dirent* e = readdir(d)) {
			const std::string name = e->d_name;
			if (name[0] == '.' || rows.size() + folders.size() + files.size() >= 2000) continue;
			struct stat st;
			if (stat((kde.browse + "/" + name).c_str(), &st)) continue;
			if (S_ISDIR(st.st_mode)) folders.push_back(name);
			else if (S_ISREG(st.st_mode)) files.push_back(name);
		}
		closedir(d);
	}
	std::sort(folders.begin(), folders.end());
	std::sort(files.begin(), files.end());
	const std::string base = kde.browse == "/" ? "" : kde.browse;
	for (const auto& name : folders)
		Add(rows, name + "/", [base, name] { kde.browse = base + "/" + name; });
	for (const auto& name : files)
		Add(rows, name, [base, name] {
			SendFile(base + "/" + name);
			Go("fox_kde");
		});
}

void Build(int type, std::vector<FoxRow>& rows) {
	rows.clear();
	if (type == kWifiList) BuildWifi(rows);
	else if (type == kWifiNet) BuildWifiNet(rows);
	else if (type == kKdeList) BuildKde(rows);
	else BuildFiles(rows);
}
}  // namespace

// ---- hooks ----
std::string foxnet::WifiText() {
	if (access(foxwifi::kScript, F_OK)) return "Wi-Fi is not included in this build";
	const std::string status = foxwifi::ReadLine("status");
	if (status.empty()) return "Wi-Fi is off";
	if (status == "Connected") return "Connected to " + foxwifi::ReadLine("ssid") + " (" + foxwifi::ReadLine("ip") + ")";
	return status == "On" ? "Wi-Fi is on, not connected" : status;
}

bool foxnet::WifiUp() { return !foxwifi::ReadLine("ip").empty(); }

void foxnet::StopForOperation() {
	std::lock_guard<std::recursive_mutex> lock(net_lock);
	kde.retry_at = Now() + 3000;  // covers the gap before tw_busy is set
	StopKde();
}

void foxnet::Tick() {
	{
		std::lock_guard<std::recursive_mutex> lock(net_lock);
		const bool locked = DataManager::GetIntValue("tw_is_encrypted") == 1;
		const std::string command = DataManager::GetStrValue("fox_net_cmd");
		if (command == "wificonnect" || command == "wifihidden") {
			DataManager::SetValue("fox_net_cmd", "0");
			if (command == "wificonnect") {
				const std::string password = DataManager::GetStrValue("fox_wifi_pass");
				DataManager::SetValue("fox_wifi_pass", "");
				if (!locked) Connect(password);
			} else {
				wifi.selected = DataManager::GetStrValue("fox_wifi_ssid");
				wifi.selected_secure = true;
				DataManager::SetValue("fox_wifi_name", wifi.selected);
				DataManager::SetValue("fox_wifi_pass", "");
			}
		}
		if (wifi.auto_connect && !wifi.busy) {  // join the strongest saved network
			wifi.auto_connect = false;
			const auto saved = SavedNetworks();
			for (const auto& net : foxwifi::Scan())
				if (saved.count(net.ssid)) {
					wifi.selected = net.ssid;
					wifi.selected_secure = net.secure;
					Connect("");
					break;
				}
		}
		PollKde();
		if (locked || !kde.wanted || !WifiUp()) {
			StopKde();
		} else if (kde.pid < 0 && Now() >= kde.retry_at && !DataManager::GetIntValue("tw_busy") &&
		           !access(kDaemon, X_OK)) {
			kde.retry_at = Now() + 10000;
			StartKde();
		}
		SetText("fox_wifi_text", WifiText());
		SetText("fox_kde_summary", KdeSummary());
	}
	GoNow();
}

// ---- the list widget ----
GUIFoxList::GUIFoxList(xml_node<>* node) : GUIScrollList(node) {
	mType = kWifiList;
	mLastBuild = 0;
	mIconOn = PageManager::GetResources()->FindImage("checkbox_true");
	mIconOff = PageManager::GetResources()->FindImage("checkbox_false");
	if (mIconOn) SetMaxIconSize(mIconOn->GetWidth(), mIconOn->GetHeight());
	allowSelection = true;
	xml_attribute<>* type = node ? node->first_attribute("type") : nullptr;
	const std::string name = type ? type->value() : "";
	if (name == "wifinet") mType = kWifiNet;
	else if (name == "kde") mType = kKdeList;
	else if (name == "files") mType = kFileList;
}

bool GUIFoxList::Rebuild() {
	std::lock_guard<std::recursive_mutex> lock(net_lock);
	std::vector<FoxRow> rows;
	Build(mType, rows);
	bool changed = rows.size() != mRows.size();
	for (size_t i = 0; !changed && i < rows.size(); i++)
		changed = rows[i].text != mRows[i].text || rows[i].icon != mRows[i].icon;
	mRows.swap(rows);
	mLastBuild = Now();
	return changed;
}

size_t GUIFoxList::GetItemCount() const { return mRows.size(); }

void GUIFoxList::RenderItem(size_t itemindex, int yPos, bool selected) {
	if (itemindex >= mRows.size()) return;
	const FoxRow& row = mRows[itemindex];
	ImageResource* icon = row.icon == kOn ? mIconOn : row.icon == kOff ? mIconOff : nullptr;
	RenderStdItem(yPos, selected, icon, row.text.c_str());
}

void GUIFoxList::NotifySelect(size_t item) {
	if (item >= mRows.size() || !mRows[item].tap) return;
	{
		std::lock_guard<std::recursive_mutex> lock(net_lock);
		const std::function<void()> tap = mRows[item].tap;
		DataManager::Vibrate("tw_button_vibrate");
		tap();
		Rebuild();
		if (mType == kFileList) SetVisibleListLocation(0);
		mUpdate = 1;
	}
	GoNow();
}

int GUIFoxList::Update(void) {
	if (!isConditionTrue()) return 0;
	GUIScrollList::Update();
	// folders only change when tapped
	if (mType != kFileList && Now() - mLastBuild >= 500 && Rebuild()) mUpdate = 1;
	if (mUpdate) {
		mUpdate = 0;
		if (Render() == 0) return 2;
	}
	return 0;
}

void GUIFoxList::SetPageFocus(int inFocus) {
	GUIScrollList::SetPageFocus(inFocus);
	if (inFocus) {
		Rebuild();
		SetVisibleListLocation(0);
		mUpdate = 1;
	}
}
