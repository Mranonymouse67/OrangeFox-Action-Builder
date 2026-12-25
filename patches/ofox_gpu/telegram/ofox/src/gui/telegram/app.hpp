// The Telegram screens: state, drawing and touch. Uses only gr_* drawing calls,
// so it builds on a PC against test/shim.cpp as well as inside OrangeFox.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "protocol.hpp"

namespace foxtg {

struct Fonts {
  void *title = nullptr;
  void *body = nullptr;
  void *small = nullptr;
};

// Where the worker's paths live on the recovery side.
struct Paths {
  std::string state;   // the worker's /state
  std::string sdcard;  // the worker's /sdcard
};

class App {
 public:
  using Sender = std::function<bool(const aera::telegram::Message &)>;

  void Reset();
  // "Telegram" or "Signal": the screen titles and which features are offered.
  void SetService(const std::string &name) { service_ = name; }
  void SetSender(Sender sender) { send_ = std::move(sender); }
  void SetPaths(const Paths &paths) { paths_ = paths; }
  // Shown instead of the Telegram screens while starting or after a failure.
  void SetNotice(const std::string &text, bool failed);

  void Handle(const aera::telegram::Message &message);
  void Draw(int x, int y, int w, int h, const Fonts &fonts);
  void TouchDown(int x, int y);
  void TouchMove(int x, int y);
  void TouchUp();
  void Key(int ch);
  // Advances fling scrolling and timers. now is in milliseconds.
  void Tick(long long now);

  bool TakeDirty() { const bool d = dirty_; dirty_ = false; return d; }
  bool Animating() const { return velocity_ != 0; }
  bool WantsKeyboard() const { return keyboard_; }
  void SetKeyboard(bool shown) { keyboard_ = shown; dirty_ = true; }
  bool TakeExit() { const bool e = exit_; exit_ = false; return e; }
  // The menu asked for the cache to be cleared; the worker has to stop first.
  bool TakeClear() { const bool c = clear_; clear_ = false; return c; }
  void Toast(const std::string &text);

 private:
  enum class Screen { kAuth, kChats, kChat, kFiles, kPhoto, kVault };
  enum class Act {
    kNone, kClose, kField, kSubmit, kOpenChat, kBack, kReload, kVaultScreen,
    kBubble, kAttach, kSend, kCompose, kDir, kFile, kReply, kEdit, kDelete,
    kSave, kViewPhoto, kCancelSheet, kCancelContext, kMenu, kClear, kHideKeyboard
  };
  struct Field {
    std::string label, value;
    bool secret = false;
  };
  struct Chat {
    int64_t id = 0;
    uint32_t unread = 0;
    std::string title, preview, avatar;
  };
  struct Msg {
    int64_t id = 0;
    uint32_t flags = 0;
    std::string sender, avatar, body;
    uint32_t file = 0;
    uint64_t size = 0;
    std::string name, preview, saved;
    bool photo = false;
    int progress = -1;
    // Layout cache, rebuilt when the width changes.
    int wrap_width = 0;
    std::vector<std::string> lines;
  };
  struct Entry {
    std::string name;
    bool dir = false;
    uint64_t size = 0;
  };
  struct Hit {
    int x, y, w, h;
    Act act;
    int64_t arg;
  };
  struct Picture {
    void *surface = nullptr;
    long long tried = 0;
  };

  void Send(aera::telegram::Kind kind, int64_t primary = 0, int64_t secondary = 0,
            const std::string &text = {});
  void SetState(aera::telegram::AuthState state, const std::string &detail);
  void Run(Act act, int64_t arg);
  void Submit();
  void SendComposer();
  void LoadChats();
  void Open(int64_t chat);
  void Back();
  void ReadDir();
  Msg *FindMessage(int64_t id);
  Chat *FindChat(int64_t id);

  // Drawing helpers.
  int Px(int dp) const { return dp * w_ / 390; }
  void Color(uint32_t rgb, int alpha = 255);
  void Fill(int x, int y, int w, int h, uint32_t rgb);
  void Round(int x, int y, int w, int h, int radius, uint32_t rgb);
  void Line(int x0, int y0, int x1, int y1, int width);
  int Width(const std::string &text, void *font);
  int Height(void *font);
  void Text(int x, int y, const std::string &text, void *font, uint32_t rgb, int max_width);
  std::string Fit(const std::string &text, void *font, int max_width);
  std::vector<std::string> Wrap(const std::string &text, void *font, int max_width);
  void Add(int x, int y, int w, int h, Act act, int64_t arg = 0);
  void Button(int x, int y, int w, int h, const std::string &label, Act act, int64_t arg = 0,
              uint32_t rgb = 0x2f6ea5);
  void Avatar(int x, int y, int size, int64_t id, const std::string &title,
              const std::string &path);
  // mode: 0 fill and crop, 1 round, 2 fit inside
  void *Image(const std::string &worker_path, int w, int h, int mode);
  void DropImages(const std::string &worker_path);

  void Header(const std::string &title, const std::string &subtitle, Act left);
  void DrawAuth();
  void DrawChats();
  void DrawChat();
  void DrawFiles();
  void DrawPhoto();
  void DrawSheet();
  void DrawMenu();
  int MessageHeight(Msg &m, int max_width, bool group);

  Sender send_;
  std::string service_ = "Telegram";
  Paths paths_;
  Fonts fonts_;
  Screen screen_ = Screen::kAuth;
  aera::telegram::AuthState auth_ = aera::telegram::AuthState::kStarting;
  std::string detail_, error_, toast_, notice_;
  bool failed_ = false, waiting_ = false, can_change_vault_ = false;
  std::vector<Field> fields_;
  int focus_ = 0;

  std::vector<Chat> chats_, incoming_chats_;
  bool loading_chats_ = false, reload_chats_ = false;
  int empty_retries_ = 0;
  long long reload_at_ = 0, now_ = 0, toast_until_ = 0;

  int64_t chat_ = 0;
  std::deque<int64_t> history_requests_;
  std::vector<Msg> messages_;
  std::string compose_;
  int64_t reply_ = 0, edit_ = 0, edit_sent_ = 0, sheet_ = 0, photo_ = 0;
  std::string edit_text_;
  bool confirm_delete_ = false, menu_ = false, confirm_clear_ = false, clear_ = false;

  std::string dir_;
  std::vector<Entry> entries_;

  std::map<std::string, Picture> pictures_;
  std::vector<Hit> hits_;

  int x_ = 0, y_ = 0, w_ = 390, h_ = 844;
  int scroll_ = 0, max_scroll_ = 0;  // chat: distance from the newest message
  int down_x_ = 0, down_y_ = 0, last_y_ = 0, drag_px_ = 0;
  float velocity_ = 0, carry_ = 0;  // fling speed in px/ms, unmoved fraction
  long long ticked_at_ = 0, sampled_at_ = 0;
  std::unordered_map<std::string, int> widths_;  // measured text, per font
  bool touching_ = false, dragged_ = false;
  long long moved_at_ = 0;
  bool dirty_ = true, keyboard_ = false, exit_ = false;
};

// Replaces invalid or truncated UTF-8 so the font renderer never reads past the end.
std::string CleanUtf8(const std::string &text);

}  // namespace foxtg
