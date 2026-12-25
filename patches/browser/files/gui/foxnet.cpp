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
#include <cutils/properties.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

extern "C" {
#include "../twcommon.h"
}
#include "minuitwrp/minui.h"
#include "minuitwrp/truetype.hpp"
#include "rapidxml.hpp"
#include "objects.hpp"
#include "blanktimer.hpp"
#include "pages.hpp"
#include "gui.hpp"
#include "browser/foxnet.hpp"
#include "browser/kde_spawn.hpp"
#include "browser/wifi.hpp"
#include "browser/draw.hpp"

namespace {
std::recursive_mutex net_lock;
int kde_percent = -1;  // running transfer, -1 when idle
bool kde_sending = false;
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

// /data still encrypted: only KDE Connect (and the Wi-Fi it needs) is offered.
bool Locked() { return DataManager::GetIntValue("tw_is_encrypted") == 1; }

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
	std::string device, ask_code, ask_name, sent_code;
	bool paired = false, finding = false, locked = false;
	std::map<std::string, std::pair<std::string, bool>> devices;  // id: name, paired
	std::string pairing, confirm;  // id we asked; id waiting for a second tap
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
	kde.locked = Locked();
	const std::pair<const char*, const char*> places[] = {
	    {"/sdcard", "/sdcard/KDEConnect"}, {"/virtual_sd", "/virtual_sd/KDEConnect"},
	    {nullptr, "/tmp/foxkdc/files"}};
	for (const auto& place : places) {
		if (place.first && !OnStorage(place.first)) continue;
		if (kde.locked && place.first && !strcmp(place.first, "/sdcard")) continue;
		kde.files = OwnDir(place.second, kUid, kMedia, 02770);
		if (kde.files >= 0) {
			kde.path = place.second;
			break;
		}
	}
	// keys and paired devices: on /data, out of reach of Android apps
	// Before decryption use a throwaway identity, so no earlier pairing is trusted.
	if (kde.locked) {
		kde.state = OwnDir("/tmp/foxkdc/locked-state", kUid, kUid, 0700);
	} else {
		kde.state = OnStorage("/data") ? OwnDir("/data/recovery/foxkdc", kUid, kUid, 0700) : -1;
		if (kde.state < 0) kde.state = OwnDir("/tmp/foxkdc/state", kUid, kUid, 0700);
	}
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
	kde_percent = -1;
	kde.device.clear();
	kde.ask_code.clear();
	kde.sent_code.clear();
	kde.input.clear();
	kde.paired = false;
	kde.devices.clear();
	kde.pairing.clear();
	kde.confirm.clear();
}

// The status line and Send file only need to know about one device.
void PickDevice() {
	kde.device.clear();
	kde.paired = false;
	for (const auto& d : kde.devices)
		if (!kde.paired && (kde.device.empty() || d.second.second)) {
			kde.device = d.second.first;
			kde.paired = d.second.second;
		}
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
	if ((kind == "receiving" || kind == "sending") && n >= 3) {
		kde_percent = std::max(0, std::min(100, atoi(e[2].c_str())));
		kde_sending = kind == "sending";
	} else if (kind == "sent" || kind == "received" || kind == "error" || kind == "gone") {
		kde_percent = -1;
	}
	if (kind == "paired" || kind == "unpaired" || kind == "gone" ||
	    (kind == "error" && n >= 2 && e[1] == "pairing timed out"))
		kde.sent_code.clear();
	if (kind == "log" && n >= 2) {
		LOGINFO("foxkdc: %s\n", e[1].c_str());
	} else if (kind == "pairing" && n >= 3) {
		kde.pairing = e[1];
		kde.sent_code = e[2];
		kde.transfer.clear();
	} else if (kind == "ready") {
		LOGINFO("foxkdc: ready\n");
		kde.status = "Visible as OrangeFox";
	} else if (kind == "device" && n >= 4) {
		LOGINFO("foxkdc: linked to %s (%s)\n", e[3].c_str(), e[2].c_str());
		kde.devices[e[1]] = {e[3], e[2] == "paired"};
		PickDevice();
	} else if (kind == "pair-request" && n >= 4) {
		kde.ask_code = e[2];
		kde.ask_name = e[3];
		DataManager::Vibrate("tw_button_vibrate");
		gui_print("KDE Connect: %s wants to pair, code %s\n", e[3].c_str(), e[2].c_str());
	} else if (kind == "paired" && n >= 3) {
		kde.devices[e[1]] = {e[2], true};
		PickDevice();
		kde.ask_code.clear();
		kde.finding = false;
	} else if (kind == "unpaired" && n >= 2) {
		if (kde.devices.count(e[1])) kde.devices[e[1]].second = false;
		PickDevice();
		kde.ask_code.clear();
	} else if (kind == "gone") {
		if (n >= 2) kde.devices.erase(e[1]);
		PickDevice();
		kde.ask_code.clear();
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
	if (Locked()) return;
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
enum ListType { kWifiList, kWifiNet, kKdeList, kFileList, kManager, kNetwork, kMenu, kPair };
// kLabel is a heading between cards; text is "title" or "title\tsubtitle".
enum Icon { kNoIcon, kOn, kOff, kLabel, kButton, kButtonPlain };

void Add(std::vector<FoxRow>& rows, const std::string& text, std::function<void()> tap = nullptr,
         int icon = kNoIcon) {
	rows.push_back({text, icon, tap, 0, 0, nullptr});
}

// glyph is a foxdraw icon; bars is a signal level 0..4, or -1 for none
void Decorate(std::vector<FoxRow>& rows, int glyph, int bars = -1) {
	rows.back().glyph = glyph + 1;
	rows.back().bars = bars + 1;
}

int Level(int dbm, bool mobile) {
	if (dbm >= 0) return 0;
	if (mobile) return dbm >= -85 ? 4 : dbm >= -100 ? 3 : dbm >= -110 ? 2 : 1;
	return dbm >= -55 ? 4 : dbm >= -67 ? 3 : dbm >= -75 ? 2 : 1;
}

void Label(std::vector<FoxRow>& rows, const std::string& text = "") {
	Add(rows, text, nullptr, kLabel);
}

std::string Var(const char* name) { return DataManager::GetStrValue(name); }

void OpenWifi(const char* back) {
	DataManager::SetValue("fox_wifi_back", back);
	Go("browser_wifi");
}

// one row holds the whole dialog: "name\tcode", tap accepts, tap2 rejects
void BuildPair(std::vector<FoxRow>& rows) {
	Add(rows, kde.ask_name + "\t" + kde.ask_code, [] {
		foxkde::Command(kde.channel, "accept");
		kde.ask_code.clear();
	});
	rows.back().tap2 = [] {
		foxkde::Command(kde.channel, "reject");
		kde.ask_code.clear();
	};
}

// The "Advanced" card on the Menu page.
void BuildMenu(std::vector<FoxRow>& rows) {
	if (!Locked()) {
		Add(rows, "Network Manager", [] { Go("netmanager"); });
		Decorate(rows, foxdraw::kNet);
	}
	if (!Locked() && Var("fox_browser_ok") == "1") {
		Add(rows, "Browser", [] {
			DataManager::SetValue("fox_browser_kb", "0");
			Go("browser");
		});
		Decorate(rows, foxdraw::kGlobe);
	}
	if (!access(kDaemon, X_OK)) {
		Add(rows, "KDE Connect", [] { Go("fox_kde"); });
		Decorate(rows, foxdraw::kPhoneLink);
	}
	// Telegram and Signal are always last. They share one page.
	if (!access("/system/bin/fox-telegram-jail", F_OK)) {
		for (const char* service : {"Telegram", "Signal"}) {
			Add(rows, service, [service] {
				DataManager::SetValue("fox_tg_service", service);
				DataManager::SetValue("fox_tg_kb", "0");
				DataManager::SetValue("fox_tg_exit", "0");
				Go("telegram");
			});
			Decorate(rows, foxdraw::kPhoneLink);
		}
	}
}

void BuildNetwork(std::vector<FoxRow>& rows) {
	if (Locked()) return Add(rows, "Unlock data first");
	int wifi_level = WifiOn() ? 0 : -1;
	const std::string connected = ConnectedName();
	for (const auto& net : foxwifi::Scan())
		if (net.ssid == connected) wifi_level = Level(net.signal, false);
	Label(rows, "Wi-Fi");
	Add(rows, "Wi-Fi\t" + foxnet::WifiText(), [] { OpenWifi("netmanager"); });
	Decorate(rows, foxdraw::kWifi, wifi_level);
	Label(rows, "Mobile");
	char sim[PROPERTY_VALUE_MAX] = {};
	property_get("fox.data.sim", sim, "0");
	const std::string slot = sim;
	Add(rows, "Data SIM\t" + std::string(slot == "1" ? "SIM 1" : slot == "2" ? "SIM 2" : "Auto"),
	    [] { DataManager::SetValue("fox_net_cmd", "sim"); });
	Decorate(rows, foxdraw::kMobile);
	const std::string signal = Var("fox_data_signal");
	const bool data = Var("fox_data_on") == "1";
	Add(rows, "Mobile data\t" + (data ? Var("fox_data_net") + ", " + signal : std::string("Off")),
	    [] { DataManager::SetValue("fox_net_cmd", "data"); }, data ? kOn : kOff);
	Decorate(rows, foxdraw::kMobile, data ? Level(atoi(signal.c_str()), true) : -1);
	Add(rows, "5G only\tDo not fall back to 4G",
	    [] { DataManager::SetValue("fox_net_cmd", "5g"); }, Var("fox_5g_only") == "1" ? kOn : kOff);
	Decorate(rows, foxdraw::kMobile);
}

void BuildManager(std::vector<FoxRow>& rows) {
	BuildNetwork(rows);  // Wi-Fi and mobile data
}

void BuildWifi(std::vector<FoxRow>& rows) {
	if (access(foxwifi::kScript, F_OK)) return Add(rows, "Wi-Fi is not included in this build");
	const bool on = WifiOn();
	Add(rows, "Wi-Fi\t" + (wifi.busy && !on ? std::string("Turning on...") : foxnet::WifiText()),
	    ToggleWifi, on ? kOn : kOff);
	if (!on) return;
	Add(rows, wifi.busy ? "Working..." : "Scan again", [] { RunWifi("scan"); });
	Add(rows, "Add hidden network", [] {
		DataManager::SetValue("fox_wifi_ssid", "");
		Go("browser_wifi_ssid");
	});
	Label(rows, "Networks");
	auto saved = SavedNetworks();
	const std::string connected = ConnectedName();
	// Only networks that are here now. A tap joins a saved or open one at once;
	// the page with details is for the connected one, a new password or a failure.
	const bool error = !wifi.busy && !foxwifi::ReadLine("status").compare(0, 6, "Error:");
	bool listed = false;
	auto add_net = [&](const std::string& ssid, bool secure, int signal) {
		const bool here = ssid == connected;
		const bool known = saved.count(ssid);
		const bool trying = ssid == wifi.selected;
		const bool failed = trying && error;
		const std::string what = here ? "Connected" : trying && wifi.busy ? "Connecting..."
		                         : failed ? "Failed, tap for options" : known ? "Saved"
		                         : secure ? "Secured" : "Open";
		const bool details = here || failed || (secure && !known);
		Add(rows, ssid + "\t" + what + (signal < 0 ? ", " + Strength(signal) : ""), [ssid, secure, details] {
			if (wifi.busy) return;
			wifi.selected = ssid;
			wifi.selected_secure = secure;
			if (details) Go("browser_wifi_net");
			else Connect("");
		});
		Decorate(rows, foxdraw::kWifi, Level(signal, false));
	};
	for (const auto& net : foxwifi::Scan()) {
		listed = listed || net.ssid == connected;
		add_net(net.ssid, net.secure, net.signal);
	}
	// a hidden network is not in the scan, but must stay reachable while connected
	if (!connected.empty() && !listed) add_net(connected, saved[connected].password.size() > 0, 0);
}

void BuildWifiNet(std::vector<FoxRow>& rows) {
	const std::string ssid = wifi.selected;
	const auto saved = SavedNetworks();
	const bool known = saved.count(ssid);
	const bool connected = ssid == ConnectedName();
	const bool secure = wifi.selected_secure;
	Add(rows, ssid + "\t" + (wifi.busy || !foxwifi::ReadLine("status").compare(0, 6, "Error:") ? foxwifi::ReadLine("status")
	          : connected ? "Connected" : known ? "Saved, not connected" : "Not connected"));
	for (const auto& net : foxwifi::Scan())
		if (net.ssid == ssid)
			Add(rows, std::string("Security\t") + (net.secure ? "WPA2 / WPA3" : "None") + ",  signal " +
			              std::to_string(net.signal) + " dBm");
	if (connected) {
		std::ifstream in("/sys/class/net/wlan0/address");
		std::string mac;
		std::getline(in, mac);
		Add(rows, "MAC in use\t" + mac);
		Label(rows);
		Add(rows, "Disconnect", [] { RunWifi("disconnect"); });
	} else {
		Label(rows);
		Add(rows, "Connect", [secure, known] {
			if (secure && !known) AskPassword();
			else Connect("");
		});
	}
	if (secure) Add(rows, known ? "Change password" : "Enter password", AskPassword);
	const std::string mode = MacMode(ssid);
	Add(rows, std::string("Privacy\t") + (mode == "device" ? "device MAC" : mode == "new" ? "new MAC every time"
	                                      : "random MAC for this network"),
	    [ssid, mode, connected] {
		    if (wifi.busy) return;
		    wifi.mode[ssid] = mode == "random" ? "new" : mode == "new" ? "device" : "random";
		    if (connected) Connect("");  // applies at once, as on Android
	    });
	if (known && !Locked())
		Add(rows, "Forget network", [ssid] {
			Forget(ssid);
			Go("browser_wifi");
		});
}

void BuildKde(std::vector<FoxRow>& rows) {
	if (access(kDaemon, X_OK)) return Add(rows, "KDE Connect is not included in this build");
	Add(rows, "KDE Connect\t" + KdeSummary(), [] {
		kde.wanted = !kde.wanted;
		kde.retry_at = 0;
		kde.transfer.clear();
		if (!kde.wanted) StopKde();
	}, kde.wanted ? kOn : kOff);
	Decorate(rows, foxdraw::kPhoneLink);
	Add(rows, "Wi-Fi\t" + foxnet::WifiText(), [] { OpenWifi("fox_kde"); });
	Decorate(rows, foxdraw::kWifi);
	Label(rows);
	// One button per row: each tap has exactly one meaning.
	if (!Locked())
		Add(rows, "Send file", [] {
			if (kde.paired && !kde.device.empty()) Go("fox_kde_send");
			else kde.transfer = "Pair a device first";
		}, kButton);
	Add(rows, "Find devices", [] {
		kde.confirm.clear();
		if (kde.pid >= 0) {
			kde.finding = !kde.finding;  // a second tap hides the search again
			if (kde.finding) foxkde::Command(kde.channel, "find");
		} else {  // turn KDE Connect on
			kde.finding = true;
			kde.wanted = true;
			kde.retry_at = 0;
		}
	}, kButtonPlain);
	if (Locked()) Add(rows, "Data is locked\tYou can receive files, not send");
	Label(rows, "Devices");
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
	if (!kde.sent_code.empty()) {
		Add(rows, "Accept on the other device\tCode " + kde.sent_code);
		Add(rows, "Cancel pairing", [] {
			foxkde::Command(kde.channel, "cancel");
			kde.sent_code.clear();
		});
	}
	bool any_paired = false, any_new = false;
	for (const auto& d : kde.devices) {
		if (!d.second.second) continue;
		any_paired = true;
		const std::string id = d.first;
		const bool sure = kde.confirm == id;
		Add(rows, d.second.first + (sure ? "\tTap again to unpair" : "\tPaired, tap to unpair"), [id, sure] {
			if (sure) foxkde::Command(kde.channel, "unpair " + id);
			kde.confirm = sure ? "" : id;
		});
	}
	if (kde.finding || !any_paired) {
		Label(rows, "Available to pair");
		for (const auto& d : kde.devices) {
			if (d.second.second) continue;
			any_new = true;
			const std::string id = d.first;
			if (id == kde.pairing && !kde.sent_code.empty()) continue;  // shown above
			Add(rows, d.second.first + "\tTap to pair", [id] {
				if (kde.sent_code.empty()) foxkde::Command(kde.channel, "pair " + id);
			});
		}
		if (!any_new) Add(rows, "Searching\tOpen KDE Connect on the other device");
		Add(rows, "Refresh", [] { foxkde::Command(kde.channel, "find"); });
	}
	Add(rows, "Files are saved in\t" + kde.path);
	if (!kde.path.compare(0, 5, "/tmp/")) Add(rows, "That folder is in RAM and is lost on reboot");
}

void BuildFiles(std::vector<FoxRow>& rows) {
	if (Locked()) return Add(rows, "Unlock data to send files");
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
	else if (type == kManager) BuildManager(rows);
	else if (type == kNetwork) BuildNetwork(rows);
	else if (type == kMenu) BuildMenu(rows);
	else if (type == kPair) BuildPair(rows);
	else BuildFiles(rows);
}
}  // namespace

// ---- hooks ----
std::string foxnet::WifiText() {
	if (access(foxwifi::kScript, F_OK)) return "Wi-Fi is not included in this build";
	const std::string status = foxwifi::ReadLine("status");
	if (status.empty()) return "Wi-Fi is off";
	if (status == "Connected") return "Connected to " + foxwifi::ReadLine("ssid");
	return status == "On" ? "Wi-Fi is on, not connected" : status;
}

bool foxnet::WifiUp() { return !foxwifi::ReadLine("ip").empty(); }

// Operations that leave partitions mounted, several of them run just by moving
// around the UI. KDE Connect keeps running through these. Any name not listed
// here (wipe, flash, backup, restore, ...) stops it.
static bool KeepsPartitions(const std::string& operation) {
	static const char* const kNames[] = {
	    "FileExists", "Refreshing Sizes", "Command", "CommandOutput", "KillCommand",
	    "Sleep", "SleepCounter", "AppendDateToBackupName", "GenerateBackupName",
	    "CheckBackupName", "Check Partition Lifetime Writes", "Copy Log",
	    "Set Language", "Restore Defaults", "Start MTP", "Stop MTP"};
	for (const char* name : kNames)
		if (operation == name) return true;
	return false;
}

void foxnet::StopForOperation(const std::string& operation) {
	if (KeepsPartitions(operation)) return;
	std::lock_guard<std::recursive_mutex> lock(net_lock);
	if (kde_percent >= 0) {
		LOGINFO("foxkdc: transfer stopped by %s\n", operation.c_str());
		kde.transfer = "Transfer stopped by " + operation;
	}
	kde.retry_at = Now() + 3000;  // covers the gap before tw_busy is set
	StopKde();
}

void foxnet::Tick() {
	static bool popup = false;
	bool ask = false;
	{
		std::lock_guard<std::recursive_mutex> lock(net_lock);
		const bool locked = Locked();
		const std::string command = DataManager::GetStrValue("fox_net_cmd");
		if (command == "wificonnect" || command == "wifihidden") {
			DataManager::SetValue("fox_net_cmd", "0");
			if (command == "wificonnect") {
				const std::string password = DataManager::GetStrValue("fox_wifi_pass");
				DataManager::SetValue("fox_wifi_pass", "");
				Connect(password);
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
		// No screen timeout during a transfer. A screen switched off by hand stays off.
		if (kde_percent >= 0 && !blankTimer.isScreenOff()) blankTimer.resetTimerAndUnblank();
		if (kde.pid >= 0 && kde.locked != locked) {  // just unlocked: switch to the real identity
			StopKde();
			kde.retry_at = 0;
		}
		if (!kde.wanted || !WifiUp()) {
			StopKde();
		} else if (kde.pid < 0 && Now() >= kde.retry_at && !DataManager::GetIntValue("tw_busy") &&
		           !access(kDaemon, X_OK)) {
			kde.retry_at = Now() + 10000;
			StartKde();
		}
		SetText("fox_wifi_text", WifiText());
		SetText("fox_kde_summary", KdeSummary());
		ask = kde.pid >= 0 && !kde.ask_code.empty() && !DataManager::GetIntValue("tw_busy");
	}
	if (ask != popup) {  // outside net_lock, like page changes
		popup = ask;
		gui_changeOverlay(ask ? "fox_pair" : "");
	}
	GoNow();
}

// ---- the list widget ----
static bool name_is_menu(xml_node<>* node) {
	xml_attribute<>* type = node ? node->first_attribute("type") : nullptr;
	return type && !strcmp(type->value(), "menu");
}

// The dialog's two buttons, in the same 1080-wide units as it is drawn.
static foxdraw::Rect PairButton(int x, int y, int w, bool accept) {
	auto px = [w](int v) { return v * w / 1080; };
	return {x + px(accept ? 555 : 105), y + px(556), px(420), px(124)};
}

int GUIFoxList::Render(void) {
	if (mType != kPair) return GUIScrollList::Render();
	if (!isConditionTrue() || mRows.empty() || !mFont || !mFont->GetResource()) return 0;
	void* font = mFont->GetResource();
	auto theme = [](const char* name, uint32_t fallback) {
		const std::string v = DataManager::GetStrValue(name);
		if (v.size() < 7 || v[0] != '#') return fallback;
		return static_cast<uint32_t>(strtoul(v.substr(1, 6).c_str(), nullptr, 16));
	};
	auto mix = [](uint32_t a, uint32_t b, int percent) {
		uint32_t out = 0;
		for (int s = 0; s <= 16; s += 8)
			out |= ((((a >> s) & 255) * (100 - percent) + ((b >> s) & 255) * percent) / 100) << s;
		return out;
	};
	const uint32_t back = theme("background", 0x202226), accent = theme("accent", 0xED6D00);
	const uint32_t ink = (mFontColor.red << 16) | (mFontColor.green << 8) | mFontColor.blue;
	const bool light = ((back >> 8) & 255) > 128;
	const uint32_t card = mix(back, 0xFFFFFF, light ? 65 : 8);
	auto px = [this](int v) { return v * mRenderW / 1080; };
	const int cx = mRenderX + mRenderW / 2;
	auto centre = [&](int y, const std::string& s, int width, uint32_t rgb) {
		foxdraw::Color(rgb);
		gr_textEx_scaleW(cx, mRenderY + px(y), s.c_str(), font, px(width), CENTER_X_ONLY, 0);
	};
	foxdraw::Box({mRenderX + px(60), mRenderY, px(960), px(740)}, px(64), card);
	foxdraw::Box({cx - px(72), mRenderY + px(48), px(144), px(144)}, px(72), mix(card, accent, 16));
	static foxdraw::Icon phone;
	phone.Draw(foxdraw::kPhoneLink, cx, mRenderY + px(120), px(84), accent);
	const std::string& text = mRows[0].text;
	const size_t tab = text.find('\t');
	const std::string code = text.substr(tab + 1);
	centre(224, "Pair with " + text.substr(0, tab) + "?", 860, ink);
	centre(286, "Make sure both screens show this code", 860, mix(card, ink, 65));
	foxdraw::Box({mRenderX + px(105), mRenderY + px(382), px(870), px(126)}, px(32), mix(card, ink, 7));
	const int count = code.size(), step = std::min(62, 800 / std::max(1, count));
	for (int i = 0; i < count; i++)  // spaced out so it is easy to compare
		foxdraw::Color(ink), gr_textEx_scaleW(cx + px(step) * (2 * i - count + 1) / 2,
		    mRenderY + px(445) - mFontHeight / 2, code.substr(i, 1).c_str(), font, px(step), CENTER_X_ONLY, 0);
	for (bool accept : {false, true}) {
		const foxdraw::Rect b = PairButton(mRenderX, mRenderY, mRenderW, accept);
		foxdraw::Box(b, b.h / 2, accept ? accent : mix(card, ink, 9));
		foxdraw::Color(accept ? 0xFFFFFF : ink);
		gr_textEx_scaleW(b.x + b.w / 2, b.y + (b.h - mFontHeight) / 2, accept ? "Accept" : "Reject", font,
		                 b.w, CENTER_X_ONLY, 0);
	}
	return 0;
}

int GUIFoxList::NotifyTouch(TOUCH_STATE state, int x, int y) {
	if (mType == kPair) {
		if (state == TOUCH_START) mTouchX = x, mTouchY = y;
		if (state != TOUCH_RELEASE) return 0;
		std::lock_guard<std::recursive_mutex> lock(net_lock);
		for (bool accept : {false, true}) {
			const foxdraw::Rect b = PairButton(mRenderX, mRenderY, mRenderW, accept);
			// pressed and released on the same button
			if (mRows.empty() || !b.Has(x, y) || !b.Has(mTouchX, mTouchY)) continue;
			DataManager::Vibrate("tw_button_vibrate");
			(accept ? mRows[0].tap : mRows[0].tap2)();
		}
		return 0;
	}
	return GUIScrollList::NotifyTouch(state, x, y);
}

GUIFoxList::GUIFoxList(xml_node<>* node) : GUIScrollList(node) {
	mType = kWifiList;
	mLastBuild = 0;
	mTouchX = 0;
	mTouchY = 0;
	actualItemHeight = name_is_menu(node) ? 144 : std::max(152, 2 * mFontHeight + 48);
	mSeparatorH = 0;
	allowSelection = true;
	xml_attribute<>* type = node ? node->first_attribute("type") : nullptr;
	const std::string name = type ? type->value() : "";
	if (name == "wifinet") mType = kWifiNet;
	else if (name == "kde") mType = kKdeList;
	else if (name == "files") mType = kFileList;
	else if (name == "manager") mType = kManager;
	else if (name == "network") mType = kNetwork;
	else if (name == "menu") mType = kMenu;
	else if (name == "pair") mType = kPair;

	// The base list ignores <group>, so without this the card colour is unset
	// (black): take the one the native cards on the Menu page use.
	if (mType == kMenu) {
		bool found = false;
		const COLOR color = LoadAttrColor(FindNode(node, "group"), "color", &found);
		if (found) groupColor = color;
		else ConvertStrToColor(DataManager::GetStrValue("groupitems_clr"), &groupColor);
	}
}

bool GUIFoxList::Rebuild() {
	std::lock_guard<std::recursive_mutex> lock(net_lock);
	std::vector<FoxRow> rows;
	Build(mType, rows);
	bool changed = rows.size() != mRows.size();
	for (size_t i = 0; !changed && i < rows.size(); i++)
		changed = rows[i].bars != mRows[i].bars || rows[i].text != mRows[i].text || rows[i].icon != mRows[i].icon;
	mRows.swap(rows);
	mLastBuild = Now();
	return changed;
}

size_t GUIFoxList::GetItemCount() const { return mRows.size(); }

void GUIFoxList::RenderItem(size_t itemindex, int yPos, bool selected) {
	if (itemindex >= mRows.size() || !mFont || !mFont->GetResource()) return;
	const FoxRow& row = mRows[itemindex];
	void* font = mFont->GetResource();
	auto theme = [](const char* name, uint32_t fallback) {
		const std::string v = DataManager::GetStrValue(name);
		if (v.size() < 7 || v[0] != '#') return fallback;
		return static_cast<uint32_t>(strtoul(v.substr(1, 6).c_str(), nullptr, 16));
	};
	auto mix = [](uint32_t a, uint32_t b, int percent) {
		uint32_t out = 0;
		for (int s = 0; s <= 16; s += 8)
			out |= ((((a >> s) & 255) * (100 - percent) + ((b >> s) & 255) * percent) / 100) << s;
		return out;
	};
	const uint32_t back = theme("background", 0x202226), accent = theme("accent", 0xED6D00);
	const uint32_t ink = (mFontColor.red << 16) | (mFontColor.green << 8) | mFontColor.blue;
	const bool light = ((back >> 8) & 255) > 128;
	// the rows on the Menu page take their card and press colours from the list
	// style, the same ones the native cards above them use
	const bool menu = mType == kMenu;
	auto rgb = [](const COLOR& c) { return static_cast<uint32_t>((c.red << 16) | (c.green << 8) | c.blue); };
	uint32_t card = mix(mix(back, 0xFFFFFF, light ? 65 : 8), ink, selected && row.tap ? 8 : 0);
	if (menu) {
		card = rgb(groupColor);
		if (selected && row.tap && hasHighlightColor)
			card = mix(card, rgb(mHighlightColor), mHighlightColor.alpha * 100 / 255);
	}
	const uint32_t muted = mix(card, ink, 65);
	// sizes are for a 1080 wide list; the card lines up with the theme's own cards
	auto px = [this](int v) { return v * mRenderW / 1080; };
	const int x = mRenderX + px(45), w = mRenderW - px(90), h = actualItemHeight;
	const size_t tab = row.text.find('\t');
	const std::string title = row.text.substr(0, tab);
	const std::string sub = tab == std::string::npos ? "" : row.text.substr(tab + 1);
	auto text = [font](int tx, int ty, const std::string& s, int width, uint32_t rgb) {
		foxdraw::Color(rgb);
		gr_textEx_scaleW(tx, ty, s.c_str(), font, width, TOP_LEFT, 0);
	};
	if (row.icon == kLabel) {
		text(x + px(16), yPos + h - mFontHeight - px(20), title, w, muted);
		return;
	}
	if (row.icon == kButton || row.icon == kButtonPlain) {
		const bool main = row.icon == kButton;
		const int bh = h - px(24);
		// "Send file" is a rectangle with slightly eased corners, the other a pill
		foxdraw::Box({x, yPos + px(12), w, bh}, main ? px(12) : bh / 2, main ? accent : card);
		foxdraw::Color(main ? 0xFFFFFF : ink);
		gr_textEx_scaleW(x + w / 2, yPos + (h - mFontHeight) / 2, title.c_str(), font, w, CENTER_X_ONLY, 0);
		return;
	}
	auto grouped = [](int kind) { return kind != kLabel && kind != kButton && kind != kButtonPlain; };
	const bool up = itemindex > 0 && grouped(mRows[itemindex - 1].icon);
	const bool down = itemindex + 1 < mRows.size() && grouped(mRows[itemindex + 1].icon);
	const int radius = px(menu ? 32 : 40);  // 32: the native card corners
	foxdraw::Box({x, yPos, w, h}, radius, card);
	foxdraw::Color(card);
	if (up) gr_fill(x, yPos, w, radius);
	if (down) gr_fill(x, yPos + h - radius, w, radius);

	const bool toggle = row.icon == kOn || row.icon == kOff;
	const bool fan = row.glyph == foxdraw::kWifi + 1;
	const int inset = px(row.glyph ? 176 : 54);
	const int left = x + inset;
	const int width = w - inset - px(toggle ? 210 : 120) - (row.bars && !fan ? px(100) : 0);
	if (fan) {  // the Wi-Fi fan itself shows the strength
		foxdraw::WifiFan(x + px(84), yPos + h / 2, px(66), row.bars ? row.bars - 1 : 4, ink, mix(card, ink, 22));
	} else if (row.glyph) {
		static foxdraw::Icon glyphs[foxdraw::kIconCount];
		const int id = row.glyph - 1, cx = x + px(84), cy = yPos + h / 2;
		const int size = id == foxdraw::kPhoneLink ? 80 : id == foxdraw::kDownload ? 56 : 66;
		glyphs[id].Draw(static_cast<foxdraw::IconId>(id), cx, cy, px(size), ink);
	}
	if (row.bars && !fan) {
		const int bx = x + w - px(toggle ? 270 : 180), by = yPos + h / 2 + px(28);
		for (int i = 0; i < 4; i++)
			foxdraw::Box({bx + i * px(18), by - px(14 + i * 14), px(12), px(14 + i * 14)}, px(4),
			             i < row.bars - 1 ? accent : mix(card, ink, 22));
	}
	if (sub.empty()) {
		text(left, yPos + (h - mFontHeight) / 2, title, width, ink);
	} else {
		const int top = yPos + (h - 2 * mFontHeight) / 2;
		text(left, top, title, width, ink);
		text(left, top + mFontHeight, sub, width, muted);
	}
	if (toggle) {
		const bool on = row.icon == kOn;
		const int sw = px(120), sh = px(68), sx = x + w - px(48) - sw, sy = yPos + (h - sh) / 2;
		const int knob = sh - px(16);
		foxdraw::Box({sx, sy, sw, sh}, sh / 2, on ? accent : mix(card, ink, 30));
		foxdraw::Box({on ? sx + sw - knob - px(8) : sx + px(8), sy + px(8), knob, knob}, knob / 2,
		             0xFFFFFF);
	} else if (row.tap) {  // chevron
		const int size = px(18), cx = x + w - px(64), cy = yPos + h / 2;
		foxdraw::Color(ink);
		for (int i = -size; i <= size; i++)
			gr_fill(cx - abs(i), cy + i, std::max(2, px(6)), 1);
	}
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

// ---- status bar indicators, shown only while Wi-Fi or mobile data is on ----
GUIFoxSignal::GUIFoxSignal(xml_node<>* node) : GUIObject(node), mState(0), mChecked(0) {
	if (node) LoadPlacement(FindNode(node, "placement"), &mRenderX, &mRenderY, &mRenderW, &mRenderH);
}

// 0 = off, otherwise level + 1; Wi-Fi in the low byte, mobile data in the next
static int SignalState() {
	std::lock_guard<std::recursive_mutex> lock(net_lock);
	int wifi_bars = 0, data_bars = 0;
	if (WifiOn()) {
		wifi_bars = 1;
		const std::string name = ConnectedName();
		for (const auto& net : foxwifi::Scan())
			if (net.ssid == name) wifi_bars = Level(net.signal, false) + 1;
	}
	if (DataManager::GetStrValue("fox_data_on") == "1")
		data_bars = Level(atoi(DataManager::GetStrValue("fox_data_signal").c_str()), true) + 1;
	if (data_bars) {  // network generation goes in the upper half of the byte
		const std::string net = DataManager::GetStrValue("fox_data_net");
		for (int gen = 2; gen <= 5; gen++)
			if (net.find(std::to_string(gen) + "G") != std::string::npos) data_bars |= gen << 4;
	}
	if (kde.pid < 0) kde_percent = -1;
	int percent = kde_percent;
	bool sending = kde_sending;
	const std::string browser = DataManager::GetStrValue("fox_download");
	if (percent < 0 && !browser.empty()) {
		percent = atoi(browser.c_str());
		sending = false;
	}
	return wifi_bars | (data_bars << 8) | ((percent + 1) << 16) | (sending << 24);
}

// The "4G" / "5G" label: the status font at 0.8x. Loaded once per status font
// (loadFont keeps a reference each time it is called).
static TrueTypeFont* NetFont(TrueTypeFont* base) {
	static TrueTypeFont* small = nullptr;
	static std::string path;
	static int size = 0, dpi = 0;
	const int want = (base->size * 4 + 2) / 5;
	if (!small || path != base->key->path || size != want || dpi != base->dpi) {
		path = base->key->path;
		size = want;
		dpi = base->dpi;
		small = static_cast<TrueTypeFont*>(twrpTruetype::gr_ttf_loadFont(path.c_str(), size, dpi));
	}
	return small ? small : base;
}

int GUIFoxSignal::Update(void) {
	if (!isConditionTrue() || Now() - mChecked < 500) return 0;
	mChecked = Now();
	return SignalState() == mState ? 0 : 2;  // full redraw also erases old bars
}

int GUIFoxSignal::Render(void) {
	if (!isConditionTrue()) return 0;
	mState = SignalState();
	const std::string back = DataManager::GetStrValue("background");
	const bool light = back.size() >= 7 && strtoul(back.substr(3, 2).c_str(), nullptr, 16) > 128;
	const uint32_t ink = light ? 0x3F3228 : 0xF5F7FA;
	auto px = [this](int v) { return v * mRenderW / 1080; };
	int right = mRenderX + px(835);  // just left of the battery
	const int cy = mRenderY + mRenderH / 2;
	const uint32_t faint = light ? 0xC9BFB5 : 0x555A60;
	const int data = (mState >> 8) & 15, gen = (mState >> 12) & 15, wlan = mState & 255;
	if (data) {  // plain bars, no direction arrows
		const int x = right - px(46);
		for (int b = 0; b < 4; b++)
			foxdraw::Box({x + b * px(12), cy + px(18) - px(12 + b * 8), px(8), px(12 + b * 8)}, px(3),
			             b < data - 1 ? ink : faint);
		right = x - px(18);
		FontResource* res = PageManager::GetResources()->FindFont("status");
		if (gen && res && res->GetResource()) {  // "4G" / "5G" left of the bars
			TrueTypeFont* font = NetFont(static_cast<TrueTypeFont*>(res->GetResource()));
			const std::string name = std::to_string(gen) + "G";
			const int width = twrpTruetype::gr_ttf_measureEx(name.c_str(), font);
			right = x - px(8) - width;
			foxdraw::Color(ink);
			// Centre the letters themselves (not the line box, which has padding)
			// on the bars' centre. Capitals and digits are about 0.71 em tall.
			twrpTruetype::gr_ttf_getMaxFontHeight(font);  // fills in font->base
			const int cap = font->face->size->metrics.y_ppem * 71 / 100;
			gr_textEx_scaleW(right, cy + (cap + 1) / 2 - font->base, name.c_str(), font, width, TOP_LEFT, 0);
			right -= px(14);
		}
	}
	if (wlan) foxdraw::WifiFan(right - px(34), cy, px(58), wlan - 1, ink, faint);
	const int progress = (mState >> 16) & 255;
	if (!progress) return 0;
	// ring filling clockwise, with the arrowhead riding its growing end;
	// accent colour while sending, plain while receiving
	const std::string tint = DataManager::GetStrValue("accent");
	const uint32_t colour = !(mState >> 24) ? ink : tint.size() >= 7 && tint[0] == '#'
	                            ? strtoul(tint.substr(1, 6).c_str(), nullptr, 16) : 0xED6D00;
	const int r = px(18), cx = mRenderX + px(285);  // left side, after the clock
	const float done = (progress - 1) / 100.0f * 6.2831853f, thick = std::max(3, px(4));
	for (int y = -r; y <= r; y++)
		for (int x = -r; x <= r; x++) {
			const float d = std::sqrt(static_cast<float>(x * x + y * y));
			const float cover = std::min(1.0f, std::min(r + 0.5f - d, d - (r - thick) + 0.5f));
			if (cover <= 0) continue;
			float angle = std::atan2(static_cast<float>(x), static_cast<float>(-y));
			if (angle < 0) angle += 6.2831853f;
			foxdraw::Color(colour, static_cast<int>(cover * (angle <= done ? 255 : 60)));
			gr_fill(cx + x, cy + y, 1, 1);
		}
	const float mid = r - thick / 2, out_x = std::sin(done), out_y = -std::cos(done);
	const float hx = cx + 0.5f + mid * out_x, hy = cy + 0.5f + mid * out_y, wing = px(7), len = px(10);
	foxdraw::Triangle(hx - out_y * len, hy + out_x * len, hx + out_x * wing, hy + out_y * wing,
	                  hx - out_x * wing, hy - out_y * wing, colour);
	return 0;
}
