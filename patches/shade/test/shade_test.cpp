// Drives the panel with fake recovery calls: gestures, tiles, taps passed through.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <unistd.h>
enum TOUCH_STATE { TOUCH_START, TOUCH_DRAG, TOUCH_RELEASE, TOUCH_HOLD, TOUCH_REPEAT };
enum { TOP_LEFT, CENTER_X_ONLY };
static std::map<std::string, std::string> vars;
struct DataManager {
  static std::string GetStrValue(const std::string& k) { return vars[k]; }
  static int GetIntValue(const std::string& k) { return atoi(vars[k].c_str()); }
  static void SetValue(const std::string& k, const std::string& v) { vars[k] = v; }
  static void Vibrate(const std::string&) {}
};
struct TWFunc { static void Set_Brightness(const std::string&) {} };
struct FontResource { void* GetResource() { return this; } };
struct ResourceManager { FontResource* FindFont(const std::string&) const { static FontResource f; return &f; } };
static int page_touches = 0;
static std::string page = "main";
struct PageManager {
  static int NotifyTouch(TOUCH_STATE, int, int) { ++page_touches; return 0; }
  static std::string GetCurrentPage() { return page; }
  static const ResourceManager* GetResources() { static ResourceManager r; return &r; }
};
struct blanktimer { void toggleBlank() {} } blankTimer;
int gr_fb_width() { return 1080; }
int gr_fb_height() { return 2460; }
void gr_color(int, int, int, int) {}
void gr_fill(int, int, int, int) {}
void gr_noclip() {}
bool gr_gpu_active() { return true; }
void gr_gpu_round_rect(int, int, int, int, int, unsigned) {}
int gr_textEx_scaleW(int, int, const char*, void*, int, int, int) { return 0; }
int gr_save_screenshot(const char*) { return 0; }
int gui_changePage(std::string p) { page = p; return 0; }
int gui_changeOverlay(std::string) { return 0; }
#include "../src/fox_shade.inc"
using namespace fox_shade;

static void run() { for (int i = 0; i < 60; ++i) { tick(); draw(); usleep(11000); } }
static void swipe(int from, int to) {
  touch(TOUCH_START, 500, from);
  for (int i = 1; i <= 5; ++i) { usleep(11000); touch(TOUCH_DRAG, 500, from + (to - from) * i / 5); tick(); }
  touch(TOUCH_RELEASE, 500, to);
  run();
}

int main() {
  vars["fox_data_on"] = "0";
  vars["tw_brightness_max"] = "1000";
  touch(TOUCH_START, 500, 1000); touch(TOUCH_RELEASE, 500, 1000);
  assert(page_touches == 2 && !visible());          // normal touches pass through
  touch(TOUCH_START, 500, 30); touch(TOUCH_RELEASE, 500, 30);
  assert(page_touches == 4 && !visible());          // status bar tap too
  swipe(30, 600);                                   // flick down opens
  assert(spring.pos == height() && page_touches == 4);
  const Box d = tile_box(DATA);
  touch(TOUCH_START, d.x + 10, d.y + 10); touch(TOUCH_RELEASE, d.x + 10, d.y + 10);
  assert(vars["fox_net_cmd"] == "data" && visible());
  touch(TOUCH_START, 1000, slider_box().y + 40);    // slider
  touch(TOUCH_DRAG, 2000, slider_box().y + 40); touch(TOUCH_RELEASE, 2000, slider_box().y + 40);
  assert(vars["tw_brightness"] == "1000" && spring.pos == height());
  swipe(1250, 600);                                 // flick up closes
  assert(!visible());
  vars["tw_operation_state"] = "0"; tick(); vars["tw_operation_state"] = "1"; tick();
  assert(notes.size() == 1);
  // recent pages
  page = "main"; tick();
  page = "fox_wipe_menu"; tick();
  page = "tw_settings"; tick();
  swipe(2450, 1500);
  assert(rc.spring.pos == sheet_height());
  assert(cards().size() == 2 && cards()[0] == "fox_wipe_menu");
  const Box card = card_box(1);
  const int y = 2460 - sheet_height() + card.y + 10;
  touch(TOUCH_START, card.x + 10, y); touch(TOUCH_RELEASE, card.x + 10, y);
  assert(page == "main" && !visible());
  page = "lock_password"; tick();                   // no way past a lock screen
  const int before = page_touches;
  swipe(2450, 1500);
  assert(!visible() && page_touches > before && !tile_enabled(REBOOT) && !tile_enabled(CONSOLE));
  puts("ok");
}
