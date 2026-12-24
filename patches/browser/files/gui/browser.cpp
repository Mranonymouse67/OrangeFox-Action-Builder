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
#include "minuitwrp/truetype.hpp"
#include "rapidxml.hpp"
#include "objects.hpp"
#include "pages.hpp"
#include "browser/host.hpp"
#include "browser/runtime.hpp"
#include "browser/draw.hpp"
#include "gui.hpp"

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
// Open the home page once there is a connection, unless an address came first.
bool home_pending = false;
const char* const kHomePage = "https://duckduckgo.com/";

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

// Data stays on while you move between pages (the toggle is reachable from the
// tab bar), but never during an operation that touches partitions.
void StopData() {
	if (cell.worker.joinable()) cell.worker.join();
	if (Flag(CellStatus(), "enabled") && !Run({kProvider, "disconnect"}))
		LOGERR("Mobile data did not stop. Reboot before flashing.\n");
	cell.applied_mode.clear();
}

// ---- Settings that survive a reboot ----
int Zoom() {
	const int zoom = DataManager::GetIntValue("fox_browser_zoom");
	return zoom >= 50 && zoom <= 300 ? zoom : 100;
}

int CookiePolicy() {
	const std::string value = DataManager::GetStrValue("fox_browser_cookies");
	return value == "0" ? 0 : value == "2" ? 2 : 1;
}

void StartBrowser() {
	if (browser.host.Running() || browser.preparation) return;
	browser.failed = false;
	if (!browser.runtime.empty()) {
		if (!browser.host.Start(browser.runtime)) {
			browser.failed = true;
		} else {
			home_pending = true;
			browser.host.Send(foxweb::Kind::kSetZoom, 0, 0, Zoom());
			browser.host.Send(foxweb::Kind::kSetCookiePolicy, 0, 0, CookiePolicy());
		}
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

// ---- AERA look ----
constexpr uint32_t kCanvas = 0x202226, kPanel = 0x34373D, kSheet = 0x2D3036, kLine = 0x535961,
                   kText = 0xF5F7FA, kMuted = 0xAEB6BF, kAccent = 0x16C8FF, kOnAccent = 0x071116,
                   kPressed = 0x434850, kRed = 0xFF6B6B, kGreen = 0x53D18C;
using foxdraw::Box;
using foxdraw::Outlined;
using foxdraw::Rect;

void* Font(const char* name) {
	const ResourceManager* resources = PageManager::GetResources();
	FontResource* font = resources ? resources->FindFont(name) : nullptr;
	return font ? font->GetResource() : nullptr;
}

// Vertically centred in the box, cut off at its width.
void Text(const Rect& r, const std::string& text, uint32_t rgb, bool centred, const char* name = "status") {
	void* font = Font(name);
	if (!font || text.empty() || r.w <= 0) return;
	const int height = twrpTruetype::gr_ttf_getMaxFontHeight(font);
	foxdraw::Color(rgb);
	gr_textEx_scaleW(centred ? r.x + r.w / 2 : r.x, r.y + (r.h - height) / 2, text.c_str(), font, r.w,
	                 centred ? CENTER_X_ONLY : TOP_LEFT, 0);
}

void Bar(const Rect& r, int percent, uint32_t rgb) {
	Box(r, r.h / 2, kLine);
	if (percent > 0) Box({r.x, r.y, std::max(r.h, r.w * std::min(percent, 100) / 100), r.h}, r.h / 2, rgb);
}

// ---- The long-press overlay: mobile data and NR only ----
struct Overlay {
	bool open = false, dirty = false, grabbed = false, resizing = false;
	int width = 0, press = -1;
	std::string shown;
	Rect panel, data, nr, grip;
} overlay;

// The browser tab in the bottom bar, while the current page has one.
Rect tab_rect;

constexpr int kOverlayMin = 420, kOverlayMax = 900, kOverlayDefault = 520;

void LayoutOverlay() {
	const int limit = std::min(kOverlayMax, gr_fb_width() - 40);
	const int w = std::max(kOverlayMin, std::min(overlay.width, limit));
	overlay.width = w;
	const int pad = w / 20, row = w * 100 / kOverlayDefault, foot = w * 72 / kOverlayDefault;
	const int h = pad * 2 + row * 2 + foot;
	overlay.panel = {(gr_fb_width() - w) / 2, (gr_fb_height() - h) / 2, w, h};
	overlay.data = {overlay.panel.x + pad, overlay.panel.y + pad, w - 2 * pad, row};
	overlay.nr = {overlay.data.x, overlay.data.y + row, overlay.data.w, row};
	overlay.grip = {overlay.panel.x + w - 76, overlay.panel.y + h - 76, 100, 100};
}

std::string DataSummary() {
	const std::string state = DataManager::GetStrValue("fox_data_state");
	const std::string error = DataManager::GetStrValue("fox_data_error");
	if (cell.busy) return "Working...";
	if (error != "None" && !error.empty()) return error;
	if (state == "Connected") {
		const std::string signal = DataManager::GetStrValue("fox_data_signal");
		const std::string net = DataManager::GetStrValue("fox_data_net");
		return signal == "-" ? net : net + "  " + signal;
	}
	return DataManager::GetStrValue("fox_data_text");
}

void Switch(const Rect& row, const char* label, bool on) {
	const int h = row.h * 56 / 100, w = h * 9 / 5;
	const Rect track = {row.x + row.w - w, row.y + (row.h - h) / 2, w, h};
	Text({row.x + 8, row.y, row.w - w - 24, row.h}, label, kText, false, "button");
	Box(track, h / 2, on ? kAccent : kLine);
	const int knob = h - 12;
	Box({on ? track.x + w - knob - 6 : track.x + 6, track.y + 6, knob, knob}, knob / 2, on ? kOnAccent : kText);
}

void OpenOverlay() {
	overlay.width = DataManager::GetIntValue("fox_net_w");
	if (overlay.width <= 0) overlay.width = kOverlayDefault;
	LayoutOverlay();
	overlay.open = overlay.dirty = true;
	cell.last_poll = 0;
}

void CloseOverlay() {
	if (!overlay.open) return;
	overlay.open = overlay.resizing = false;
	overlay.press = -1;
	overlay.dirty = true;
}

// ---- Browser screen ----
enum Mode { kFull, kAddress, kTyping };
enum Panel { kWeb, kDownloads, kSettingsPanel };
enum Hit { kNone = -1, kAddressBar, kGo, kNav0, /* six */ kRetry = kNav0 + 6,
           kZoomOut, kZoomIn, kCookie0, /* three */ kClear = kCookie0 + 3, kNetwork, kCloseBrowser,
           kSwipe, kCancel0 };

struct Screen {
	Panel panel = kWeb;
	int press = kNone, press_y = 0;
	uint32_t revision = 0;
	int frame_top = 0;      // first source row shown while the keyboard is up
	int touch_row = 0;      // where the page was last touched, in frame pixels
	std::string url, seen;  // seen: everything drawn that can change without a frame
	std::vector<std::pair<int, Rect>> hits;
	foxdraw::Icon icons[foxdraw::kIconCount], row_close;
} ui;

int HitAt(int x, int y) {
	for (auto it = ui.hits.rbegin(); it != ui.hits.rend(); ++it)
		if (it->second.Has(x, y)) return it->first;
	return kNone;
}

void Button(int id, const Rect& r, const std::string& label, bool primary, int radius) {
	ui.hits.push_back({id, r});
	const bool down = ui.press == id;
	Box(r, radius, primary ? (down ? 0x0FA6D6 : kAccent) : (down ? kPressed : kPanel));
	Text({r.x + 8, r.y, r.w - 16, r.h}, label, primary ? kOnAccent : kText, true);
}

void GoToAddressPage() {
	DataManager::SetValue("fox_browser_url", ui.url);
	gui_changePage("browser_url");
}

void Activate(int id) {
	using foxweb::Kind;
	if (id == kAddressBar) {
		ui.panel = kWeb;
		GoToAddressPage();
	} else if (id == kGo) {
		const std::string page = PageManager::GetCurrentPage();
		if (page == "browser_typing") {
			DataManager::SetValue("fox_browser_kb", 0);
			gui_changePage("browser");
		} else if (page == "browser_url") {
			DataManager::SetValue("fox_browser_cmd", "go");
			gui_changePage("browser");
		} else {
			GoToAddressPage();
		}
	} else if (id >= kNav0 && id < kNav0 + 6) {
		const int n = id - kNav0;
		if (n == 4) ui.panel = ui.panel == kDownloads ? kWeb : kDownloads;
		else if (n == 5) ui.panel = ui.panel == kSettingsPanel ? kWeb : kSettingsPanel;
		else {
			ui.panel = kWeb;
			home_pending = false;
			if (n == 3) browser.host.Send(Kind::kOpen, 0, 0, 0, kHomePage);
			else browser.host.Send(n == 0 ? Kind::kBack : n == 1 ? Kind::kForward : Kind::kReload);
		}
	} else if (id == kRetry) {
		browser.failed = false;
		StartBrowser();
	} else if (id == kZoomOut || id == kZoomIn) {
		const int zoom = std::max(50, std::min(300, Zoom() + (id == kZoomIn ? 10 : -10)));
		DataManager::SetValue("fox_browser_zoom", zoom, 1);
		browser.host.Send(Kind::kSetZoom, 0, 0, zoom);
	} else if (id >= kCookie0 && id < kCookie0 + 3) {
		DataManager::SetValue("fox_browser_cookies", id - kCookie0, 1);
		browser.host.Send(Kind::kSetCookiePolicy, 0, 0, id - kCookie0);
	} else if (id == kClear) {
		browser.host.Send(Kind::kClearBrowsingData);
	} else if (id == kNetwork) {
		OpenOverlay();
	} else if (id == kCloseBrowser || id == kSwipe) {
		ui.panel = kWeb;
		gui_changePage("main");
	} else if (id >= kCancel0) {
		browser.host.CancelDownload(id - kCancel0);
	}
}

void DrawDownloads(const Rect& area) {
	Box(area, 28, kCanvas);
	Text({area.x + 40, area.y + 20, area.w - 80, 80}, "Downloads", kText, false, "title");
	const auto& list = browser.host.History();
	if (list.empty()) {
		Text({area.x, area.y + 180, area.w, 60}, "No downloads yet", kMuted, true);
		return;
	}
	int y = area.y + 120;
	for (auto it = list.rbegin(); it != list.rend() && y + 150 <= area.y + area.h; ++it, y += 166) {
		const Rect row = {area.x + 20, y, area.w - 40, 150};
		Box(row, 34, kPanel);
		Text({row.x + 32, row.y + 12, row.w - 180, 56}, it->name, kText, false);
		const char* state = it->state == 1 ? "Saved" : it->state == 2 ? "Failed"
		                    : it->state == 3 ? "Cancelled" : nullptr;
		Text({row.x + 32, row.y + 70, row.w - 180, 48},
		     state ? std::string(state) : std::to_string(it->percent) + "%",
		     it->state == 2 ? kRed : it->state == 1 ? kGreen : kMuted, false);
		Bar({row.x + 32, row.y + 126, row.w - 64, 8}, it->state == 1 ? 100 : it->percent,
		    it->state == 1 ? kGreen : kAccent);
		if (it->state == 0) {
			const Rect cancel = {row.x + row.w - 120, row.y + 24, 90, 80};
			ui.hits.push_back({static_cast<int>(kCancel0 + it->id), cancel});
			Box(cancel, 40, ui.press == static_cast<int>(kCancel0 + it->id) ? kPressed : kSheet);
			ui.row_close.Draw(foxdraw::kClose, cancel.x + 45, cancel.y + 40, 34, kText);
		}
	}
}

void DrawSettings(const Rect& area) {
	Box(area, 28, kCanvas);
	const int x = area.x + 40, w = area.w - 80;
	int y = area.y + 20;
	Text({x, y, w, 80}, "Browser settings", kText, false, "title");
	y += 120;
	Text({x, y, w - 420, 96}, "Zoom", kText, false);
	Button(kZoomOut, {x + w - 400, y, 110, 96}, "-", false, 48);
	Text({x + w - 280, y, 160, 96}, std::to_string(Zoom()) + "%", kAccent, true);
	Button(kZoomIn, {x + w - 110, y, 110, 96}, "+", false, 48);
	y += 140;
	Text({x, y, w, 60}, "Cookies", kText, false);
	y += 72;
	const char* const names[] = {"Block all", "First-party", "Allow all"};
	const int choice = (w - 32) / 3;
	for (int i = 0; i < 3; i++) {
		const Rect r = {x + i * (choice + 16), y, choice, 100};
		ui.hits.push_back({kCookie0 + i, r});
		const bool on = CookiePolicy() == i;
		Outlined(r, 48, on ? 0x17343D : kPanel, on ? kAccent : kLine);
		Text(r, names[i], on ? kAccent : kText, true);
	}
	y += 132;
	Button(kClear, {x, y, w, 104}, "Clear cookies & site data", false, 48);
	Text({x, y + 112, w, 50}, browser.host.Notice(), kMuted, true);
	y += 180;
	Button(kNetwork, {x, y, w, 104}, "Mobile network", false, 48);
	y += 124;
	Button(kCloseBrowser, {x, y, w, 104}, "Close browser", true, 48);
}

// Shown until the first frame arrives.
void DrawStatus(const Rect& area) {
	Box(area, 36, kPanel);
	const bool preparing = browser.preparation != nullptr;
	Text({area.x + 40, area.y + 250, area.w - 80, 90},
	     browser.failed ? "Browser stopped" : preparing ? "Preparing WebKit" : "Starting private browser",
	     kText, true, "title");
	Text({area.x + 40, area.y + 370, area.w - 80, 60}, browser.status, kMuted, true);
	if (preparing)
		Bar({area.x + 90, area.y + 480, area.w - 180, 12}, browser.preparation->progress.load(), kAccent);
	if (browser.failed) Button(kRetry, {area.x + 190, area.y + 480, area.w - 380, 110}, "Try again", true, 55);
}
}  // namespace

// ---- Hooks used by the rest of the GUI ----

// Called on every page change; shows or hides the Browser tab.
void fox_browser_refresh() {
	CloseOverlay();
	tab_rect = Rect();
	SetInt("fox_browser_ready",
	       !access("/system/bin/fox-browser-jail", X_OK) && !FindPluginZip().empty() ? 1 : 0);
}

static void StopBrowser() {
	in_background = false;
	home_pending = false;
	ui.panel = kWeb;
	ui.url.clear();
	ui.press = kNone;
	ui.frame_top = ui.touch_row = 0;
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
	StopBrowser();
}

// Nothing may hold /data or the modem while the recovery changes partitions.
void fox_browser_stop_for_operation() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!browser.host.Downloads().empty()) LOGINFO("Stopping browser downloads.\n");
	StopBrowser();
	StopData();
}

// Called on every GUI loop pass: keeps data status and downloads going.
void fox_browser_background() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	UpdateQuickSettings();
	if (in_background) {
		browser.host.Poll();
		browser.host.Acknowledge();
		if (!browser.host.Running() || browser.host.Downloads().empty()) StopBrowser();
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

int fox_overlay_update() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (overlay.open) {
		const std::string now = std::to_string(DataManager::GetIntValue("fox_data_on")) +
		                        std::to_string(DataManager::GetIntValue("fox_5g_only")) + DataSummary();
		if (now != overlay.shown) {
			overlay.shown = now;
			overlay.dirty = true;
		}
	}
	if (overlay.dirty) {
		overlay.dirty = false;
		return 2;
	}
	return overlay.grabbed ? 1 : 0;
}

bool fox_overlay_open() { return overlay.open; }

void fox_overlay_render() {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!overlay.open) return;
	const Rect& p = overlay.panel;
	Outlined(p, 40, kSheet, kLine);
	Switch(overlay.data, "Mobile data", DataManager::GetIntValue("fox_data_on") != 0);
	Switch(overlay.nr, "NR only", DataManager::GetIntValue("fox_5g_only") != 0);
	const int y = overlay.nr.y + overlay.nr.h;
	foxdraw::Color(kLine);
	gr_fill(overlay.nr.x, y + 4, overlay.nr.w, 1);
	Text({overlay.nr.x + 8, y + 8, overlay.nr.w - 56, p.y + p.h - y - 16}, DataSummary(), kMuted, false);
	// resize grip
	foxdraw::Color(overlay.resizing ? kAccent : kMuted);
	for (int i = 0; i < 3; i++)
		for (int k = 0; k <= 8 + i * 8; k++)
			gr_fill(p.x + p.w - 22 - k, p.y + p.h - 30 - i * 8 + k, 2, 2);
}

// Returns true when the overlay consumed the touch.
bool fox_overlay_touch(TOUCH_STATE state, int x, int y) {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (state == TOUCH_START) {
		overlay.grabbed = overlay.open && !tab_rect.Has(x, y);
		if (!overlay.grabbed) return false;
		overlay.resizing = overlay.grip.Has(x, y);
		overlay.press = overlay.resizing ? -1 : overlay.data.Has(x, y) ? 0 : overlay.nr.Has(x, y) ? 1
		                : overlay.panel.Has(x, y) ? -1 : 2;
		overlay.dirty = overlay.resizing;
		return true;
	}
	if (!overlay.grabbed) return false;
	if (overlay.resizing && (state == TOUCH_DRAG || state == TOUCH_RELEASE) && x >= 0) {
		// The panel stays centred, so it grows twice as fast as the finger moves.
		overlay.width = 2 * (x - gr_fb_width() / 2) + 40;
		LayoutOverlay();
		overlay.dirty = true;
	}
	if (state != TOUCH_RELEASE) return true;
	overlay.grabbed = false;
	if (overlay.resizing) {
		overlay.resizing = false;
		DataManager::SetValue("fox_net_w", overlay.width, 1);
	} else if (overlay.press == 0 && overlay.data.Has(x, y)) {
		cell.last_poll = 0;
		ToggleData();
		DataManager::Vibrate("tw_button_vibrate");
	} else if (overlay.press == 1 && overlay.nr.Has(x, y)) {
		cell.last_poll = 0;
		Toggle5g();
		DataManager::Vibrate("tw_button_vibrate");
	} else if (overlay.press == 2 && !overlay.panel.Has(x, y)) {
		CloseOverlay();
	}
	overlay.press = -1;
	overlay.dirty = true;
	return true;
}

// ---- Browser tab: tap opens the browser, a one second hold the toggles ----
GUIBrowserTab::GUIBrowserTab(xml_node<>* node) : GUIObject(node) {
	mPressed = mHeld = false;
	mSince = 0;
	int x = 0, y = 0, w = 0, h = 0;
	if (node) LoadPlacement(FindNode(node, "placement"), &x, &y, &w, &h);
	SetActionPos(x, y, w, h);
	SetRenderPos(x, y, w, h);
}

int GUIBrowserTab::Render(void) {
	if (isConditionTrue()) tab_rect = {mRenderX, mRenderY, mRenderW, mRenderH};
	return 0;
}

int GUIBrowserTab::Update(void) {
	if (!mPressed || mHeld) return mPressed ? 1 : 0;
	if (Now() - mSince < 1000) return 1;  // keeps the GUI loop awake while timing
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	mHeld = true;
	if (!overlay.open) {
		OpenOverlay();
		DataManager::Vibrate("tw_button_vibrate");
	}
	return 2;
}

int GUIBrowserTab::NotifyTouch(TOUCH_STATE state, int x, int y) {
	if (!isConditionTrue()) return -1;
	const bool inside = IsInRegion(x, y);
	if (state == TOUCH_START) {
		mPressed = true;
		mHeld = false;
		mSince = Now();
	} else if (mPressed && state == TOUCH_DRAG && !inside) {
		mPressed = false;
	} else if (mPressed && state == TOUCH_RELEASE) {
		mPressed = false;
		if (mHeld || !inside) return 0;
		if (fox_overlay_open()) {
			std::lock_guard<std::recursive_mutex> lock(browser_lock);
			CloseOverlay();
		} else {
			DataManager::Vibrate("tw_button_vibrate");
			DataManager::SetValue("fox_browser_kb", 0);
			gui_changePage("browser");
		}
	}
	return 0;
}

// ---- Browser view: AERA's address bar, toolbar and web viewport ----
GUIBrowser::GUIBrowser(xml_node<>* node) : GUIObject(node) {
	mFrameX = mFrameY = mFrameW = mFrameH = 0;
	mLastX = mLastY = 0;
	mTouching = false;
	mLastFrame = 0;
	mMode = kFull;
	int x = 0, y = 0, w = 0, h = 0;
	if (node) {
		LoadPlacement(FindNode(node, "placement"), &x, &y, &w, &h);
		xml_attribute<>* mode = node->first_attribute("mode");
		if (mode && !strcmp(mode->value(), "address")) mMode = kAddress;
		if (mode && !strcmp(mode->value(), "typing")) mMode = kTyping;
	}
	SetActionPos(x, y, w, h);
	SetRenderPos(x, y, w, h);
}

int GUIBrowser::Render(void) {
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	if (!isConditionTrue()) return 0;
	const int x = mRenderX, y = mRenderY, w = mRenderW;
	ui.hits.clear();
	// Only the toolbar for now: the rest depends on whether a page covers it.
	foxdraw::Color(kCanvas);
	gr_fill(x, y, w, 196);

	const Rect address = {x + 18, y, w - 204, 84};
	Outlined(address, 42, kPanel, mMode == kAddress ? kAccent : kLine);
	if (mMode != kAddress) {
		ui.hits.push_back({kAddressBar, address});
		Text({address.x + 34, address.y, address.w - 68, address.h},
		     ui.url.empty() ? "Search or enter address" : ui.url, ui.url.empty() ? kMuted : kText, false);
	}
	Button(kGo, {x + w - 174, y, 156, 84}, mMode == kTyping ? "Done" : "Go", true, 42);

	const int button = (w - 36 - 5 * 18) / 6;
	for (int i = 0; i < 6; i++) {
		const Rect r = {x + 18 + i * (button + 18), y + 94, button, 80};
		const bool usable = browser.host.Running() &&
		                    (i != 0 || browser.host.CanBack()) && (i != 1 || browser.host.CanForward());
		if (usable) ui.hits.push_back({kNav0 + i, r});
		const bool active = (i == 4 && ui.panel == kDownloads) || (i == 5 && ui.panel == kSettingsPanel);
		Box(r, 40, ui.press == kNav0 + i ? kPressed : active ? 0x17343D : kPanel);
		ui.icons[i].Draw(static_cast<foxdraw::IconId>(i), r.x + r.w / 2, r.y + r.h / 2, 44,
		                 active ? kAccent : kText, usable ? 255 : 100);
	}
	if (browser.host.Running() && browser.host.Progress() < 100)
		Bar({x + 18, y + 182, w - 36, 6}, browser.host.Progress(), kAccent);

	// Viewport: 1:1 when the screen has room for it, which is sharpest and cheapest.
	const Rect area = {x, y + 196, w, mRenderH - 196};
	int width = std::min(area.w, foxweb::kWidth);
	int height = width * foxweb::kHeight / foxweb::kWidth;
	if (mMode == kFull && height > area.h) {
		height = area.h;
		width = height * foxweb::kWidth / foxweb::kHeight;
	}
	mFrameX = area.x + (area.w - width) / 2;
	mFrameY = area.y;
	mFrameW = width;
	mFrameH = std::min(height, area.h);
	// With the keyboard up the page keeps its size and slides so that the spot
	// you touched stays visible.
	const int rows = mFrameH * foxweb::kHeight / height;
	ui.frame_top = mMode == kFull ? 0 : std::max(0, std::min(ui.touch_row - rows * 3 / 5,
	                                                        foxweb::kHeight - rows));

	const uint8_t* pixels = browser.host.Pixels();
	// Acknowledge first so the worker fills the other slot while this one is copied.
	// A failed send unmaps the buffers, so fetch the pointer again.
	if (pixels) {
		browser.host.Acknowledge();
		pixels = browser.host.Pixels();
	}
	foxdraw::Color(kCanvas);
	if (ui.panel == kWeb && pixels) {
		// Paint only what the page leaves uncovered.
		const int right = mFrameX + mFrameW, bottom = mFrameY + mFrameH;
		gr_fill(x, area.y, mFrameX - x, mFrameH);
		gr_fill(right, area.y, x + w - right, mFrameH);
		gr_fill(x, bottom, w, y + mRenderH - bottom);
	} else {
		gr_fill(x, area.y, w, y + mRenderH - area.y);
	}
	if (ui.panel == kDownloads) DrawDownloads(area);
	else if (ui.panel == kSettingsPanel) DrawSettings(area);
	else if (pixels) gr_blit_bgra_scaled(pixels + static_cast<size_t>(ui.frame_top) * foxweb::kWidth * 4,
	                                    foxweb::kWidth, rows, foxweb::kWidth * 4,
	                                    mFrameX, mFrameY, mFrameW, mFrameH);
	else DrawStatus(area);

	// Bottom-edge handle: swipe up to leave.
	if (mMode == kFull && area.h - mFrameH >= 30)
		Box({x + w / 2 - 110, y + mRenderH - 20, 220, 8}, 4, kLine);
	return 0;
}

int GUIBrowser::Update(void) {
	if (!isConditionTrue()) return 0;
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	in_background = false;

	const std::string command = DataManager::GetStrValue("fox_browser_cmd");
	if (browser.preparation) {
		if (!browser.preparation->done.load(std::memory_order_acquire)) {
			const int percent = browser.preparation->progress.load();
			const std::string status = "Unpacking browser " + std::to_string(percent) + "%";
			if (status == browser.status) return 1;
			SetStatus(status);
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
		if (!browser.failed) {
			StartBrowser();
			return 2;
		}
	}

	const bool frame = browser.host.Poll();
	if (!browser.host.Running() && !browser.failed) {
		browser.failed = true;
		LOGINFO("Browser: %s\n", browser.host.Status().c_str());
		SetStatus(browser.host.Status());
		return 2;
	}
	if (browser.host.Running()) {
		SetStatus(browser.host.Status());
		const std::string& status = browser.host.Status();
		if (!status.compare(0, 7, "http://") || !status.compare(0, 8, "https://")) ui.url = status;

		if (home_pending && browser.host.Pixels() && Flag(CellStatus(), "connected")) {
			home_pending = false;
			browser.host.Send(foxweb::Kind::kOpen, 0, 0, 0, kHomePage);
		}
		if (command == "go") {
			DataManager::SetValue("fox_browser_cmd", "0");
			const std::string url = foxweb::Address(DataManager::GetStrValue("fox_browser_url"));
			if (!url.empty()) {
				home_pending = false;
				ui.panel = kWeb;
				browser.host.Send(foxweb::Kind::kOpen, 0, 0, 0, url.c_str());
			}
		}
		const int keyboard = browser.host.TakeKeyboard();
		if (keyboard) DataManager::SetValue("fox_browser_kb", keyboard > 0 ? 1 : 0);
	}

	const std::string seen = std::to_string(browser.host.Revision()) + browser.status +
	                         std::to_string(browser.failed) + std::to_string(Zoom()) +
	                         std::to_string(CookiePolicy());
	const bool changed = seen != ui.seen;
	ui.seen = seen;
	// A frame behind a panel is only acknowledged, by the next Render().
	if (frame) mLastFrame = Now();
	if (frame || changed) return 2;
	// Returning non-zero keeps the GUI loop from idling (1 s poll) while the
	// page is still active.
	return mTouching || Now() - mLastFrame < 3000 ? 1 : 0;
}

int GUIBrowser::NotifyTouch(TOUCH_STATE state, int x, int y) {
	if (!isConditionTrue()) return -1;
	std::lock_guard<std::recursive_mutex> lock(browser_lock);
	const bool page = ui.panel == kWeb && browser.host.Running() && browser.host.Pixels() &&
	                  mFrameW > 0 && mFrameH > 0;
	if (state == TOUCH_START) {
		mTouching = false;
		ui.press = HitAt(x, y);
		ui.press_y = y;
		if (ui.press != kNone) {
			mLastFrame = Now();
			return Render();
		}
		if (mMode == kFull && y >= mFrameY + mFrameH) {
			ui.press = kSwipe;
			return 0;
		}
		if (!page || x < mFrameX || y < mFrameY || x >= mFrameX + mFrameW || y >= mFrameY + mFrameH) return 0;
		mTouching = true;
	} else if (ui.press != kNone) {
		if (state == TOUCH_RELEASE) {
			const int id = ui.press;
			const bool hit = id == kSwipe ? y >= 0 && ui.press_y - y >= 60 : HitAt(x, y) == id;
			ui.press = kNone;
			mLastFrame = Now();
			Render();
			if (hit) {
				if (id != kSwipe) DataManager::Vibrate("tw_button_vibrate");
				Activate(id);
				ui.seen.clear();  // forces a redraw
			}
		}
		return 0;
	}
	if (!mTouching || (state != TOUCH_START && state != TOUCH_DRAG && state != TOUCH_RELEASE)) return 0;
	const foxweb::Kind kind = state == TOUCH_START ? foxweb::Kind::kTouchDown
	                          : state == TOUCH_DRAG ? foxweb::Kind::kTouchMove : foxweb::Kind::kTouchUp;
	if (state == TOUCH_RELEASE) mTouching = false;
	if (x >= 0 && y >= 0) {
		// Screen pixel -> frame pixel (allowing for the keyboard slide) -> CSS pixel.
		const int column = (x - mFrameX) * foxweb::kWidth / mFrameW;
		const int row = ui.frame_top + (y - mFrameY) * foxweb::kWidth / mFrameW;
		// Only full screen: sliding the page under a finger would be worse.
		if (state == TOUCH_START && mMode == kFull) ui.touch_row = row;
		mLastX = std::max(0, std::min(column * foxweb::kViewWidth / foxweb::kWidth, foxweb::kViewWidth - 1));
		mLastY = std::max(0, std::min(row * foxweb::kViewHeight / foxweb::kHeight, foxweb::kViewHeight - 1));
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
