// Pull-down quick settings and notifications, drawn over the current page.
// Included by gui.cpp; all calls come from the GUI thread.
#include <algorithm>
#include <deque>
#include <string>
#include <time.h>
#include "minuitwrp/truetype.hpp"
#include "fox_motion.hpp"

int gui_changePage(std::string page);
int gui_changeOverlay(std::string overlay);
extern blanktimer blankTimer;

namespace fox_shade {

struct Note { std::string title, text; };
static std::deque<Note> notes;

static foxmotion::Spring spring;  // pos = pixels of the panel on screen
static foxmotion::Fling finger;
static double last_tick = 0;
static bool captured = false, dragging = false, sliding = false, redraw = false;
static int down_x = 0, down_y = 0, shot_wait = 0, last_op_state = -1;
static double down_pos = 0;

static float unit() { return gr_fb_width() / 1080.0f; }
static int U(int v) { return static_cast<int>(v * unit()); }
static int height() { return std::min<int>(U(1300), gr_fb_height()); }
static bool shade_visible() { return spring.pos > 0.5 || spring.target > 0; }

// ---- recent pages: a sheet pulled up from the bottom edge ----
struct Recent {
  foxmotion::Spring spring;  // pos = pixels on screen
  foxmotion::Fling finger;
  std::deque<std::string> pages;  // newest first
  bool captured = false, dragging = false, unlocked = false;
  int down_x = 0, down_y = 0;
  double down_pos = 0;
};
static Recent rc;

static bool recents_visible() { return rc.spring.pos > 0.5 || rc.spring.target > 0; }
bool visible() { return shade_visible() || recents_visible(); }

static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
static bool lock_page(const std::string& p) {
  return p.empty() || has(p, "lock") || has(p, "pass") || has(p, "decrypt") || has(p, "splash");
}
// Nothing may jump pages before the home page was reached, or from a lock screen.
static bool may_navigate() {
  return rc.unlocked && !DataManager::GetIntValue("tw_busy") && !lock_page(PageManager::GetCurrentPage());
}

static void track_page() {
  const std::string page = PageManager::GetCurrentPage();
  if (page == "main") rc.unlocked = true;
  if (!rc.unlocked || lock_page(page) || has(page, "action") || has(page, "confirm") || has(page, "slideout"))
    return;
  if (!rc.pages.empty() && rc.pages.front() == page) return;
  for (auto it = rc.pages.begin(); it != rc.pages.end(); ++it)
    if (*it == page) {
      rc.pages.erase(it);
      break;
    }
  rc.pages.push_front(page);
  if (rc.pages.size() > 7) rc.pages.pop_back();  // the current page plus six cards
  if (recents_visible()) redraw = true;
}

static std::string page_title(std::string p) {
  if (p == "main") return "Home";
  for (const char* prefix : {"fox_", "tw_"})
    if (p.rfind(prefix, 0) == 0) p.erase(0, std::string(prefix).size());
  for (char& c : p)
    if (c == '_') c = ' ';
  if (!p.empty() && p[0] >= 'a' && p[0] <= 'z') p[0] -= 32;
  return p;
}

void notify(const std::string& title, const std::string& text) {
  notes.push_front({title, text});
  if (notes.size() > 4) notes.pop_back();
  redraw = true;
}

// ---- layout, in panel coordinates ----
enum Tile { DATA, NR, SHOT, CONSOLE, SCREEN, REBOOT, TILES };
struct Box { int x, y, w, h; };
static bool inside(const Box& b, int x, int y) {
  return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}
static Box slider_box() { return {U(48), U(140), static_cast<int>(gr_fb_width()) - U(96), U(96)}; }
static Box tile_box(int i) {
  const int w = (static_cast<int>(gr_fb_width()) - U(48) * 2 - U(24) * 2) / 3;
  return {U(48) + (i % 3) * (w + U(24)), U(276) + (i / 3) * U(184), w, U(160)};
}
static Box clear_box() { return {static_cast<int>(gr_fb_width()) - U(248), U(660), U(200), U(70)}; }

static bool has_net() { return !DataManager::GetStrValue("fox_data_on").empty(); }
static bool tile_enabled(int i) {
  if (i == DATA || i == NR) return has_net() && !DataManager::GetIntValue("tw_busy");
  if (i == CONSOLE || i == REBOOT) return may_navigate();
  return true;
}
static bool tile_on(int i) {
  if (i == DATA) return DataManager::GetStrValue("fox_data_on") == "1";
  if (i == NR) return DataManager::GetStrValue("fox_5g_only") == "1";
  return false;
}

static void close_now() {
  spring.pos = spring.target = spring.vel = 0;
  redraw = true;
}

static void tap_tile(int i) {
  if (!tile_enabled(i)) return;
  DataManager::Vibrate("tw_button_vibrate");
  switch (i) {
    case DATA: DataManager::SetValue("fox_net_cmd", "data"); break;
    case NR: DataManager::SetValue("fox_net_cmd", "5g"); break;
    case SHOT: close_now(); shot_wait = 3; break;  // capture once the panel is gone
    case CONSOLE: close_now(); gui_changeOverlay("console"); break;
    case SCREEN: close_now(); blankTimer.toggleBlank(); break;
    case REBOOT: close_now(); gui_changePage("reboot"); break;
  }
  redraw = true;
}

static void set_brightness(int x) {
  const int max = DataManager::GetIntValue("tw_brightness_max");
  if (max <= 0) return;
  const Box s = slider_box();
  double f = static_cast<double>(x - s.x) / s.w;
  f = f < 0.04 ? 0.04 : f > 1 ? 1 : f;  // never fully black
  const std::string value = std::to_string(static_cast<int>(f * max));
  DataManager::SetValue("tw_brightness", value);
  TWFunc::Set_Brightness(value);
  redraw = true;
}

static int sheet_height() { return std::min<int>(U(820), gr_fb_height()); }
// cards in sheet coordinates; the current page is not listed
static Box card_box(int i) {
  const int w = (static_cast<int>(gr_fb_width()) - U(48) * 2 - U(24)) / 2;
  return {U(48) + (i % 2) * (w + U(24)), U(150) + (i / 2) * U(204), w, U(180)};
}
static Box recent_clear_box() { return {static_cast<int>(gr_fb_width()) - U(248), U(50), U(200), U(70)}; }
static std::deque<std::string> cards() {
  std::deque<std::string> out = rc.pages;
  if (!out.empty() && out.front() == PageManager::GetCurrentPage()) out.pop_front();
  if (out.size() > 6) out.pop_back();
  return out;
}

static int recents_touch(TOUCH_STATE state, int x, int y) {
  const double now = foxmotion::now();
  const int H = sheet_height(), screen = gr_fb_height();
  if (state == TOUCH_START) {
    rc.captured = true;
    rc.dragging = false;
    rc.down_x = x;
    rc.down_y = y;
    rc.down_pos = rc.spring.pos;
    rc.spring.target = rc.spring.pos;  // a touch catches a moving sheet
    rc.spring.vel = 0;
    rc.finger.reset();
    rc.finger.sample(now, y);
  } else if (state == TOUCH_DRAG) {
    rc.finger.sample(now, y);
    if (abs(y - rc.down_y) > U(20)) rc.dragging = true;
    if (rc.dragging) {
      double p = rc.down_pos + (rc.down_y - y);
      p = p < 0 ? 0 : p > H ? H : p;
      rc.spring.pos = rc.spring.target = p;
      redraw = true;
    }
  } else if (state == TOUCH_RELEASE) {
    rc.captured = false;
    if (rc.dragging) {
      rc.finger.start(now);
      const bool open = rc.finger.v < 0 || (rc.finger.v == 0 && rc.spring.pos > H / 2.0);
      rc.spring.target = open ? H : 0;
      rc.spring.vel = -rc.finger.v;
      last_tick = now;
    } else if (rc.down_pos <= 0.5) {
      // a plain tap on the bottom edge still reaches the page
      PageManager::NotifyTouch(TOUCH_START, rc.down_x, rc.down_y);
      PageManager::NotifyTouch(TOUCH_RELEASE, x, y);
    } else {
      rc.spring.target = H;
      const int py = y - (screen - static_cast<int>(rc.spring.pos));
      if (py < 0) {
        rc.spring.target = 0;  // tapped above the sheet
      } else if (inside(recent_clear_box(), x, py)) {
        rc.pages.clear();
        redraw = true;
      } else if (may_navigate()) {
        const auto list = cards();
        for (size_t i = 0; i < list.size(); ++i)
          if (inside(card_box(i), x, py)) {
            DataManager::Vibrate("tw_button_vibrate");
            rc.spring.pos = rc.spring.target = rc.spring.vel = 0;
            redraw = true;
            gui_changePage(list[i]);
            break;
          }
      }
    }
  }
  return 0;
}

static int shade_touch(TOUCH_STATE state, int x, int y);

// Takes the place of PageManager::NotifyTouch.
int touch(TOUCH_STATE state, int x, int y) {
  if (state == TOUCH_START) {
    rc.captured = false;
    if (!shade_visible() &&
        (recents_visible() || (y > static_cast<int>(gr_fb_height()) - U(50) && may_navigate() &&
                               !has(PageManager::GetCurrentPage(), "browser")))) {
      captured = false;
      return recents_touch(state, x, y);
    }
  } else if (rc.captured) {
    return recents_touch(state, x, y);
  }
  return shade_touch(state, x, y);
}

static int shade_touch(TOUCH_STATE state, int x, int y) {
  const double now = foxmotion::now();
  if (state == TOUCH_START) {
    captured = shade_visible() || y < U(90);
    if (!captured) return PageManager::NotifyTouch(state, x, y);
    down_x = x;
    down_y = y;
    down_pos = spring.pos;
    dragging = false;
    spring.target = spring.pos;  // a touch catches a moving panel
    spring.vel = 0;
    const int py = y - (static_cast<int>(spring.pos) - height());
    sliding = spring.pos >= height() - 1 && inside(slider_box(), x, py);
    if (sliding) set_brightness(x);
    finger.reset();
    finger.sample(now, y);
    return 0;
  }
  if (!captured) return PageManager::NotifyTouch(state, x, y);

  if (state == TOUCH_DRAG) {
    if (sliding) {
      set_brightness(x);
      return 0;
    }
    finger.sample(now, y);
    if (abs(y - down_y) > U(20)) dragging = true;
    if (dragging) {
      double p = down_pos + (y - down_y);
      p = p < 0 ? 0 : p > height() ? height() : p;
      spring.pos = spring.target = p;
      redraw = true;
    }
  } else if (state == TOUCH_RELEASE) {
    captured = false;
    if (sliding) {
      spring.target = height();
    } else if (dragging) {
      finger.start(now);
      const bool open = finger.v > 0 || (finger.v == 0 && spring.pos > height() / 2.0);
      spring.target = open ? height() : 0;
      spring.vel = finger.v;
      last_tick = now;
    } else if (down_pos <= 0.5) {
      // a plain tap on the status bar still reaches the page
      PageManager::NotifyTouch(TOUCH_START, down_x, down_y);
      PageManager::NotifyTouch(TOUCH_RELEASE, x, y);
    } else {
      spring.target = height();
      const int py = y - (static_cast<int>(spring.pos) - height());
      if (y >= spring.pos) {
        spring.target = 0;  // tapped below the panel
      } else if (inside(clear_box(), x, py)) {
        notes.clear();
        redraw = true;
      } else {
        for (int i = 0; i < TILES; ++i)
          if (inside(tile_box(i), x, py)) tap_tile(i);
      }
    }
  }
  return 0;
}

// Once per GUI loop. True when the whole screen must be drawn again.
bool tick() {
  const double now = foxmotion::now();
  const double dt = std::min(now - last_tick, 0.05);
  last_tick = now;

  const int op = DataManager::GetIntValue("tw_operation_state");
  if (last_op_state == 0 && op == 1)
    notify(DataManager::GetIntValue("tw_operation_status") == 0 ? "Operation finished" : "Operation failed",
           DataManager::GetStrValue("tw_operation"));
  last_op_state = op;

  bool moving = false;
  if (!(captured && !sliding) && (spring.pos != spring.target || spring.vel != 0)) {
    spring.step(dt);
    if (spring.pos < 0) spring.pos = 0, spring.vel = 0;
    if (spring.pos > height()) spring.pos = height(), spring.vel = 0;
    if (spring.settled()) spring.pos = spring.target, spring.vel = 0;
    moving = true;
  }

  if (shot_wait && --shot_wait == 0) {
    char path[96];
    snprintf(path, sizeof(path), "/sdcard/Screenshot_%ld.png", static_cast<long>(time(nullptr)));
    const bool ok = gr_save_screenshot(path) >= 0;
    notify(ok ? "Screenshot saved" : "Screenshot failed", path);
  }

  track_page();
  if (!rc.captured && (rc.spring.pos != rc.spring.target || rc.spring.vel != 0)) {
    rc.spring.step(dt);
    if (rc.spring.pos < 0) rc.spring.pos = 0, rc.spring.vel = 0;
    if (rc.spring.pos > sheet_height()) rc.spring.pos = sheet_height(), rc.spring.vel = 0;
    if (rc.spring.settled()) rc.spring.pos = rc.spring.target, rc.spring.vel = 0;
    moving = true;
  }

  const bool out = moving || redraw;
  redraw = false;
  return out;
}

static void rect(int x, int y, int w, int h, int radius, unsigned rgb, unsigned a = 255) {
  gr_color(rgb >> 16, (rgb >> 8) & 255, rgb & 255, a);
  if (gr_gpu_active())
    gr_gpu_round_rect(x, y, w, h, radius, 15);
  else
    gr_fill(x, y, w, h);
}

static void text(int x, int y, int w, const std::string& s, unsigned rgb, bool centred = false) {
  const ResourceManager* res = PageManager::GetResources();
  FontResource* font = res ? res->FindFont("status") : nullptr;
  if (!font || !font->GetResource() || s.empty()) return;
  gr_color(rgb >> 16, (rgb >> 8) & 255, rgb & 255, 255);
  gr_textEx_scaleW(centred ? x + w / 2 : x, y, s.c_str(), font->GetResource(), w,
                   centred ? CENTER_X_ONLY : TOP_LEFT, 0);
}

static void draw_recents() {
  if (rc.spring.pos <= 0.5) return;
  const int W = gr_fb_width(), H = sheet_height();
  const int top = static_cast<int>(gr_fb_height()) - static_cast<int>(rc.spring.pos);
  gr_noclip();
  rect(0, 0, W, gr_fb_height(), 0, 0x000000, static_cast<unsigned>(150 * rc.spring.pos / H));
  rect(0, top, W, H + U(40), U(40), 0x10213A);
  rect(W / 2 - U(60), top + U(18), U(120), U(10), U(5), 0x93AECF);
  const auto list = cards();
  text(U(48), top + U(66), W / 2, list.empty() ? "No recent pages" : "Recent", 0x93AECF);
  const Box c = recent_clear_box();
  if (!list.empty()) text(c.x, top + c.y + U(16), c.w, "Clear", 0x4DB5FF, true);
  for (size_t i = 0; i < list.size(); ++i) {
    const Box b = card_box(i);
    rect(b.x, top + b.y, b.w, b.h, U(36), 0x21395C);
    text(b.x + U(24), top + b.y + U(68), b.w - U(48), page_title(list[i]), 0xF2F7FF, true);
  }
}

// Called just before every flip.
void draw() {
  draw_recents();
  if (spring.pos <= 0.5) return;
  const int W = gr_fb_width(), H = height();
  const int top = static_cast<int>(spring.pos) - H;
  gr_noclip();
  rect(0, 0, W, gr_fb_height(), 0, 0x000000, static_cast<unsigned>(150 * spring.pos / H));
  rect(0, top - U(40), W, H + U(40), U(40), 0x10213A);

  char clock[16] = "";
  const time_t t = time(nullptr);
  struct tm parts;
  if (localtime_r(&t, &parts)) strftime(clock, sizeof(clock), "%H:%M", &parts);
  text(U(48), top + U(48), W / 2, clock, 0xF2F7FF);
  text(W - U(248), top + U(48), U(200), DataManager::GetStrValue("tw_battery"), 0x93AECF);

  const Box s = slider_box();
  const int max = DataManager::GetIntValue("tw_brightness_max");
  const double f = max > 0 ? std::min(1.0, DataManager::GetIntValue("tw_brightness") / static_cast<double>(max)) : 0;
  rect(s.x, top + s.y, s.w, s.h, s.h / 2, 0x21395C);
  rect(s.x, top + s.y, std::max(s.h, static_cast<int>(s.w * f)), s.h, s.h / 2, 0x4DB5FF);

  static const char* const names[TILES] = {"Data", "5G only", "Screenshot", "Console", "Screen off", "Reboot"};
  for (int i = 0; i < TILES; ++i) {
    const Box b = tile_box(i);
    const bool on = tile_on(i);
    rect(b.x, top + b.y, b.w, b.h, U(44), on ? 0x4DB5FF : 0x21395C);
    text(b.x, top + b.y + U(58), b.w, names[i], on ? 0x04182B : tile_enabled(i) ? 0xF2F7FF : 0x5C7291, true);
  }

  const Box c = clear_box();
  text(U(48), top + c.y + U(16), W / 2, notes.empty() ? "No notifications" : "Notifications", 0x93AECF);
  if (!notes.empty()) text(c.x, top + c.y + U(16), c.w, "Clear", 0x4DB5FF, true);
  int y = top + c.y + U(90);
  for (const Note& n : notes) {
    rect(U(48), y, W - U(96), U(120), U(32), 0x162A45);
    text(U(80), y + U(18), W - U(160), n.title, 0xF2F7FF);
    text(U(80), y + U(66), W - U(160), n.text, 0x93AECF);
    y += U(136);
  }
  rect(W / 2 - U(60), top + H - U(28), U(120), U(10), U(5), 0x93AECF);
}

}  // namespace fox_shade

