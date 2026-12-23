/*
	Browser view for OrangeFox: shows frames from the isolated AERA browser
	worker and forwards touch and keyboard input to it.

	This file is free software: you can redistribute it and/or modify it under
	the terms of the GNU General Public License as published by the Free
	Software Foundation, either version 3 of the License, or (at your option)
	any later version.
*/
#include <atomic>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <stdlib.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <ziparchive/zip_archive.h>
#include <mutex>

#include <cutils/properties.h>

extern "C" {
#include "../twcommon.h"
}
#include "minuitwrp/minui.h"
#include "rapidxml.hpp"
#include "objects.hpp"
#include "pages.hpp"
#include "browser/host.hpp"
#include "browser/runtime.hpp"

namespace {
// One browser shared by all browser pages, so switching to the address or
// keyboard page keeps the session alive. Only the GUI thread touches this,
// except for the preparation thread's writes to `preparation`.
struct Browser {
	foxweb::Host host;
	foxweb::Preparation* preparation = nullptr;
	std::thread worker;
	std::string runtime, status;
	bool failed = false;
} browser;

// operation_start() runs on the action thread, everything else on the GUI thread.
std::recursive_mutex browser_lock;
// The user left the browser while files were still downloading.
bool in_background = false;

void SetStatus(const std::string& status) {
	if (status == browser.status) return;
	browser.status = status;
	DataManager::SetValue("fox_browser_status", status);
}

void JoinWorker() {
	if (browser.worker.joinable()) browser.worker.join();
	delete browser.preparation;
	browser.preparation = nullptr;
}

long long Now() {
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

// Set by the workflow, relative to the storage root.
const std::string kZipDir = "@FOX_ZIP_DIR@";
const std::string kDownloadDir = "/sdcard/@FOX_DOWNLOAD_DIR@";

// /virtual_sd only counts when something writable is mounted there; the bare
// ramdisk folder would accept files and lose them on reboot.
std::string HomeDir() {
	struct stat root, sd;
	if (!stat("/", &root) && !stat("/virtual_sd", &sd) && root.st_dev != sd.st_dev &&
	    !access("/virtual_sd", W_OK))
		return "/virtual_sd/" + kZipDir;
	return "/sdcard/" + kZipDir;
}

bool IsBrowserZip(const std::string& path) {
	ZipArchiveHandle zip;
	bool ok = OpenArchive(path.c_str(), &zip) == 0;
	ZipEntry64 entry;
	ok = ok && FindEntry(zip, "runtime.xz", &entry) == 0 &&
	     FindEntry(zip, "plugin.json", &entry) == 0;
	CloseArchive(zip);
	return ok;
}

// Newest browser zip in the zip folders or the download folder.
std::string FindPluginZip() {
	std::string best;
	time_t newest = 0;
	for (const std::string& dir : {"/virtual_sd/" + kZipDir, "/sdcard/" + kZipDir, kDownloadDir}) {
		DIR* d = opendir(dir.c_str());
		if (!d) continue;
		while (dirent* e = readdir(d)) {
			const std::string name = e->d_name;
			if (name.size() < 5 || strcasecmp(name.c_str() + name.size() - 4, ".zip")) continue;
			const std::string path = dir + "/" + name;
			struct stat st;
			if (stat(path.c_str(), &st) || !S_ISREG(st.st_mode)) continue;
			if ((best.empty() || st.st_mtime > newest) && IsBrowserZip(path)) {
				best = path;
				newest = st.st_mtime;
			}
		}
		closedir(d);
	}
	return best;
}

// Moves the zip into HomeDir(). Keeps using it where it is if that fails.
std::string PlaceZip(const std::string& path) {
	const std::string dir = HomeDir();
	const std::string to = dir + path.substr(path.find_last_of('/'));
	if (to == path) return path;
	for (size_t at = dir.find('/', 1);; at = dir.find('/', at + 1)) {
		mkdir(dir.substr(0, at).c_str(), 0775);
		if (at == std::string::npos) break;
	}
	if (!rename(path.c_str(), to.c_str())) return to;
	const std::string part = to + ".part";
	std::ifstream in(path, std::ios::binary);
	std::ofstream out(part, std::ios::binary | std::ios::trunc);
	if (in && out) out << in.rdbuf();
	out.close();
	if (in && out && !rename(part.c_str(), to.c_str())) {
		unlink(path.c_str());
		return to;
	}
	unlink(part.c_str());
	return path;
}

bool ExtractMember(ZipArchiveHandle zip, const char* name, const std::string& to) {
	ZipEntry64 entry;
	if (FindEntry(zip, name, &entry) != 0) return false;
	const int fd = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0) return false;
	const bool ok = ExtractEntryToFile(zip, &entry, fd) == 0;
	close(fd);
	return ok;
}

// Runs on the preparation thread.
void PrepareFromZip(foxweb::Preparation* state, const std::string& found) {
	const std::string path = PlaceZip(found);
	char folder[] = "/tmp/fox-zip-XXXXXX";
	if (!mkdtemp(folder)) {
		state->error = "Could not create a temporary folder.";
		state->done.store(true, std::memory_order_release);
		return;
	}
	const std::string manifest = std::string(folder) + "/plugin.json";
	const std::string payload = std::string(folder) + "/runtime.xz";
	ZipArchiveHandle zip;
	const bool ok = OpenArchive(path.c_str(), &zip) == 0 &&
	                ExtractMember(zip, "plugin.json", manifest) &&
	                ExtractMember(zip, "runtime.xz", payload);
	CloseArchive(zip);
	if (ok) {
		foxweb::PrepareRuntime(*state, folder);
	} else {
		state->error = "Could not read the browser zip (is there enough free RAM?)";
		state->done.store(true, std::memory_order_release);
	}
	unlink(manifest.c_str());
	unlink(payload.c_str());
	rmdir(folder);
}

// ---- Quick settings: mobile data and 5G only ----
const char* const kProvider = "/system/bin/aera-cellular-provider";
const char* const kRat = "/system/bin/aera-rat";
const char* const kApn = "@FOX_APN@";
// Network mode for this recovery session (gone after a reboot):
// auto, 4g, 5g (5G only) or nr-lte (5G + 4G).
const char* const kModeProp = "fox.data.rat";

struct Cellular {
	std::thread worker;
	std::atomic<bool> busy{false};
	std::atomic<bool> rat_done{false};
	std::atomic<bool> rat_ok{false};
	std::atomic<bool> request_failed{false};
	std::string applied_mode;  // empty: nothing applied to this connection yet
	long long last_poll = 0;
} cell;

// Blocking. Only call from the worker thread or when leaving the browser.
bool Run(const std::vector<std::string>& args) {
	std::vector<char*> argv;
	for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
	argv.push_back(nullptr);
	const pid_t pid = fork();
	if (pid == 0) {
		execv(argv[0], argv.data());
		_exit(127);
	}
	int status = 0;
	if (pid < 0 || waitpid(pid, &status, 0) != pid) return false;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string CellStatus() {
	std::ifstream in("/tmp/aera-cellular/status.json");
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool Flag(const std::string& json, const char* key) {
	return json.find(std::string("\"") + key + "\":true") != std::string::npos;
}

std::string Value(const std::string& json, const char* key) {
	const std::string name = std::string("\"") + key + "\":";
	size_t pos = json.find(name);
	if (pos == std::string::npos) return "";
	pos += name.size();
	if (pos < json.size() && json[pos] == '"') {
		const size_t end = json.find('"', pos + 1);
		return end == std::string::npos ? "" : json.substr(pos + 1, end - pos - 1);
	}
	return json.substr(pos, json.find_first_of(",}", pos) - pos);
}

template <typename Job>
void InBackground(Job job) {
	if (cell.busy) return;
	if (cell.worker.joinable()) cell.worker.join();
	cell.busy = true;
	cell.worker = std::thread([job] {
		job();
		cell.busy = false;
	});
}

std::string SavedMode() {
	char value[PROPERTY_VALUE_MAX] = {};
	property_get(kModeProp, value, "");
	return value;
}

void SetRadioMode(const std::string& mode, const std::string& sim) {
	std::string arg;
	if (mode == "5g") arg = "0x40";
	else if (mode == "4g" || mode == "lte") arg = "lte";
	else if (mode == "auto" || mode == "nr-lte") arg = mode;
	else return;
	InBackground([arg, sim] {
		std::vector<std::string> args = {kRat, "set", arg};
		if (sim == "1" || sim == "2") {
			args.push_back("--sub");
			args.push_back(sim);
		}
		cell.rat_ok = Run(args);
		cell.rat_done = true;
	});
}

void SetInt(const char* name, int value) {
	if (DataManager::GetIntValue(name) != value) DataManager::SetValue(name, value);
}

void SetText(const char* name, const std::string& value) {
	if (DataManager::GetStrValue(name) != value) DataManager::SetValue(name, value);
}

void ToggleData() {
	if (cell.busy) return;
	const bool on = Flag(CellStatus(), "enabled");
	cell.request_failed = false;
	cell.applied_mode.clear();
	InBackground([on] {
		const bool ok = on ? Run({kProvider, "disconnect"})
		                   : Run({kProvider, "connect", kApn, "0"});
		cell.request_failed = !ok;
	});
}

// Only saves the choice; UpdateQuickSettings() applies it once connected.
void Toggle5g() {
	property_set(kModeProp, SavedMode() == "5g" ? "auto" : "5g");
}

void UpdateQuickSettings() {
	const long long now = Now();
	if (now - cell.last_poll < 500) return;
	cell.last_poll = now;
	const std::string json = CellStatus();
	const bool enabled = Flag(json, "enabled");
	const bool connected = Flag(json, "connected");
	if (cell.rat_done.exchange(false) && !cell.rat_ok) {
		property_set(kModeProp, "auto");
		cell.applied_mode = "auto";
	}
	if (!connected) cell.applied_mode.clear();
	const std::string mode = SavedMode();
	if (connected && !mode.empty() && mode != cell.applied_mode && !cell.busy) {
		cell.applied_mode = mode;
		SetRadioMode(mode, Value(json, "active_subscription"));
	}
	SetInt("fox_data_on", enabled ? 1 : 0);
	SetInt("fox_5g_only", mode == "5g" ? 1 : 0);
	std::string text;
	if (access(kProvider, X_OK)) text = "Mobile data is not included in this build";
	else if (cell.request_failed) text = "Request failed. See /tmp/recovery.log";
	else text = Value(json, "message");
	SetText("fox_data_text", text.empty() ? "Mobile data is off" : text);
	auto shown = [&json](const char* key) {
		const std::string v = Value(json, key);
		return v.empty() ? std::string("-") : v;
	};
	const std::string state = Value(json, "state");
	SetText("fox_data_state", connected ? "Connected" : state.empty() ? "Off" : state);
	const std::string carrier = Value(json, "operator");
	const std::string tech = Value(json, "technology");
	SetText("fox_data_net", tech.empty() ? "-" : carrier.empty() ? tech : carrier + " " + tech);
	SetText("fox_data_signal", Flag(json, "signal_valid") ? Value(json, "signal_dbm") + " dBm" : "-");
	SetText("fox_data_ip", shown("address"));
	// The service reports modem failures as "QMI error N (request M)".
	const std::string message = Value(json, "message");
	const size_t at = message.find("QMI error ");
	std::string code = "None";
	if (at != std::string::npos) {
		const size_t end = message.find(')', at);
		code = message.substr(at, end == std::string::npos ? end : end - at + 1);
	} else if (state == "error" || cell.request_failed) {
		code = "No code, see message below";
	}
	SetText("fox_data_error", code);
}

// Data is never left on outside the browser, so nothing can be flashed while
// the modem is up.
void StopData() {
	if (cell.worker.joinable()) cell.worker.join();
	if (Flag(CellStatus(), "enabled") && !Run({kProvider, "disconnect"}))
		LOGERR("Mobile data did not stop. Reboot before flashing.\n");
	cell.applied_mode.clear();
}

void StartBrowser() {
	if (browser.host.Running() || browser.preparation) return;
	browser.failed = false;
	if (!browser.runtime.empty()) {
		if (!browser.host.Start(browser.runtime)) browser.failed = true;
		SetStatus(browser.host.Status());
		return;
	}
	const std::string zip = FindPluginZip();
	if (zip.empty()) {
		browser.failed = true;
		SetStatus("Put the browser zip in " + HomeDir());
		return;
	}
	browser.preparation = new foxweb::Preparation;
	foxweb::Preparation* state = browser.preparation;
	browser.worker = std::thread([state, zip] { PrepareFromZip(state, zip); });
}
}  // namespace

// Called by the GUI on every page change; shows or hides the Browser tab.
void fox_browser_refresh() {
	SetInt("fox_browser_ready",
	       !access("/system/bin/fox-browser-jail", X_OK) && !FindPluginZip().empty() ? 1 : 0);
}

static void FullStop() {
	in_background = false;
	StopData();
	if (browser.preparation) browser.preparation->cancel = true;
	JoinWorker();
	browser.host.Stop();
	if (!browser.runtime.empty()) foxweb::RemoveRuntime(browser.runtime);
	browser.runtime.clear();
	browser.status.clear();
	browser.failed = false;
}

// Called when the GUI leaves the browser pages.
void fox_browser_shutdown() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (browser.host.Running() && !browser.host.Downloads().empty()) {
		in_background = true;
		return;
	}
	FullStop();
}

// Nothing may hold /data or the modem while the recovery changes partitions.
void fox_browser_stop_for_operation() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!browser.host.Downloads().empty()) LOGINFO("Stopping browser downloads.\n");
	FullStop();
}

// Called on every GUI loop pass: keeps background downloads going.
void fox_browser_background() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (in_background) {
		browser.host.Poll();
		browser.host.Acknowledge();
		if (!browser.host.Running() || browser.host.Downloads().empty()) FullStop();
	}
	std::string label = "Browser";
	const auto& active = browser.host.Downloads();
	if (!active.empty()) {
		int total = 0;
		for (const auto& d : active) total += d.second;
		label = "DL " + std::to_string(total / static_cast<int>(active.size())) + "%";
	}
	SetText("fox_dl_label", label);
}

GUIBrowser::GUIBrowser(xml_node<>* node) : GUIObject(node) {
	mFrameX = mFrameY = mFrameW = mFrameH = 0;
	mLastX = mLastY = 0;
	mTouching = false;
	mLastFrame = 0;
	int x = 0, y = 0, w = 0, h = 0;
	if (node) LoadPlacement(FindNode(node, "placement"), &x, &y, &w, &h);
	SetActionPos(x, y, w, h);
	SetRenderPos(x, y, w, h);
	// Largest rectangle with the frame's aspect ratio, centred.
	mFrameW = w;
	mFrameH = w * foxweb::kHeight / foxweb::kWidth;
	if (mFrameH > h) {
		mFrameH = h;
		mFrameW = h * foxweb::kWidth / foxweb::kHeight;
	}
	mFrameX = x + (w - mFrameW) / 2;
	mFrameY = y + (h - mFrameH) / 2;
}

int GUIBrowser::Render(void) {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!isConditionTrue()) return 0;
	gr_color(32, 35, 41, 255);
	gr_fill(mRenderX, mRenderY, mRenderW, mRenderH);
	const uint8_t* pixels = browser.host.Pixels();
	if (pixels) {
		gr_blit_bgra_scaled(pixels, foxweb::kWidth, foxweb::kHeight, foxweb::kWidth * 4,
		                    mFrameX, mFrameY, mFrameW, mFrameH);
		browser.host.Acknowledge();
	}
	return 0;
}

int GUIBrowser::Update(void) {
	if (!isConditionTrue()) return 0;
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	in_background = false;

	const std::string command = DataManager::GetStrValue("fox_browser_cmd");
	if (command == "stopdl") {
		DataManager::SetValue("fox_browser_cmd", "0");
		browser.host.CancelDownloads();
	}
	if (command == "data" || command == "5g") {
		DataManager::SetValue("fox_browser_cmd", "0");
		cell.last_poll = 0;
		if (command == "data") ToggleData();
		else Toggle5g();
	}
	UpdateQuickSettings();

	if (browser.preparation) {
		if (!browser.preparation->done.load(std::memory_order_acquire)) {
			SetStatus("Unpacking browser " +
			          std::to_string(browser.preparation->progress.load()) + "%");
			return 2;
		}
		const bool verified = browser.preparation->verified;
		const std::string directory = browser.preparation->directory;
		const std::string error = browser.preparation->error;
		JoinWorker();
		if (verified) {
			browser.runtime = directory;
			StartBrowser();
		} else {
			browser.failed = true;
			SetStatus(error);
		}
		return 2;
	}

	if (!browser.host.Running()) {
		if (browser.failed) return 0;
		StartBrowser();
		return 2;
	}

	const bool frame = browser.host.Poll();
	if (!browser.host.Running()) {
		browser.failed = true;
		LOGINFO("Browser: %s\n", browser.host.Status().c_str());
		SetStatus(browser.host.Status());
		return 2;
	}
	SetStatus(browser.host.Status());

	if (!command.empty() && command != "0") {
		DataManager::SetValue("fox_browser_cmd", "0");
		if (command == "back") browser.host.Send(foxweb::Kind::kBack);
		else if (command == "forward") browser.host.Send(foxweb::Kind::kForward);
		else if (command == "reload") browser.host.Send(foxweb::Kind::kReload);
		else if (command == "go") {
			const std::string url =
			    foxweb::Address(DataManager::GetStrValue("fox_browser_url"));
			if (!url.empty()) browser.host.Send(foxweb::Kind::kOpen, 0, 0, 0, url.c_str());
		}
	}

	const int keyboard = browser.host.TakeKeyboard();
	if (keyboard) DataManager::SetValue("fox_browser_kb", keyboard > 0 ? 1 : 0);

	if (frame) {
		mLastFrame = Now();
		return 2;
	}
	// Returning non-zero keeps the GUI loop from idling (1 s poll) while the
	// page is still active.
	return Now() - mLastFrame < 3000 ? 1 : 0;
}

int GUIBrowser::NotifyTouch(TOUCH_STATE state, int x, int y) {
	if (!isConditionTrue()) return -1;
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!browser.host.Running() || mFrameW <= 0 || mFrameH <= 0) return 0;
	foxweb::Kind kind;
	if (state == TOUCH_START) {
		if (x < mFrameX || y < mFrameY || x >= mFrameX + mFrameW || y >= mFrameY + mFrameH)
			return 0;
		kind = foxweb::Kind::kTouchDown;
		mTouching = true;
	} else if (state == TOUCH_DRAG && mTouching) {
		kind = foxweb::Kind::kTouchMove;
	} else if (state == TOUCH_RELEASE && mTouching) {
		kind = foxweb::Kind::kTouchUp;
		mTouching = false;
	} else {
		return 0;
	}
	if (x >= 0 && y >= 0) {
		mLastX = (x - mFrameX) * foxweb::kViewWidth / mFrameW;
		mLastY = (y - mFrameY) * foxweb::kViewHeight / mFrameH;
		if (mLastX < 0) mLastX = 0;
		if (mLastY < 0) mLastY = 0;
		if (mLastX >= foxweb::kViewWidth) mLastX = foxweb::kViewWidth - 1;
		if (mLastY >= foxweb::kViewHeight) mLastY = foxweb::kViewHeight - 1;
	}
	mLastFrame = Now();
	browser.host.Send(kind, mLastX, mLastY, 0);
	return 0;
}

int GUIBrowser::NotifyCharInput(int ch) {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!browser.host.Running() || ch <= 0 || mFrameW <= 0) return 1;
	mLastFrame = Now();
	browser.host.Send(foxweb::Kind::kKey, 0, 0, ch);
	return 0;
}
