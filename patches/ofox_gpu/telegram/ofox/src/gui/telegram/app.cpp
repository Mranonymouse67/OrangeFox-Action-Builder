#include "app.hpp"
#include "qr.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "minuitwrp/minui.h"
#include "minuitwrp/truetype.hpp"

namespace tg = aera::telegram;

namespace foxtg {
namespace {
constexpr uint32_t kBg = 0x0e1621, kBar = 0x17212b, kText = 0xf5f5f5, kDim = 0x8d9dad,
                   kAccent = 0x6ab3f3, kBlue = 0x2f6ea5, kIn = 0x182533, kOut = 0x2b5278,
                   kMeta = 0xa9bfd3, kRed = 0xe06c6c;
constexpr uint32_t kAvatarColors[] = {0x3d7fb8, 0x2e8b57, 0xb0563c, 0x7256b3,
                                      0x9a7420, 0xa8487a, 0x2b7f86, 0x56677a};
constexpr size_t kMaxMessages = 600, kMaxChats = 500, kMaxInput = 1800;

std::vector<std::string> Split(const std::string &text) {
  std::vector<std::string> out;
  size_t at = 0;
  for (;;) {
    const size_t end = text.find('\n', at);
    out.push_back(text.substr(at, end - at));
    if (end == std::string::npos) return out;
    at = end + 1;
  }
}

size_t Utf8Length(unsigned char c) {
  if (c < 0x80) return 1;
  if ((c & 0xe0) == 0xc0 && c >= 0xc2) return 2;
  if ((c & 0xf0) == 0xe0) return 3;
  if ((c & 0xf8) == 0xf0 && c <= 0xf4) return 4;
  return 0;
}

void PopCodepoint(std::string &s) {
  while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80) s.pop_back();
  if (!s.empty()) s.pop_back();
}

void Wipe(std::string &s) {
  std::fill(s.begin(), s.end(), '\0');
  s.clear();
}

std::string Size(uint64_t bytes) {
  char out[32];
  if (bytes >= 1024 * 1024) snprintf(out, sizeof(out), "%.1f MB", bytes / 1048576.0);
  else snprintf(out, sizeof(out), "%llu KB", static_cast<unsigned long long>((bytes + 1023) / 1024));
  return out;
}

// Opens /state/<avatars|previews>/<file> without following any link the worker
// may have planted.
int OpenPicture(const std::string &state, const std::string &worker_path) {
  for (const char *folder : {"avatars", "previews"}) {
    const std::string prefix = std::string("/state/") + folder + "/";
    if (worker_path.compare(0, prefix.size(), prefix)) continue;
    const std::string leaf = worker_path.substr(prefix.size());
    if (leaf.empty() || leaf[0] == '.' || leaf.find('/') != std::string::npos) return -1;
    const int root = open(state.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return -1;
    const int sub = openat(root, folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(root);
    if (sub < 0) return -1;
    const int file = openat(sub, leaf.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    close(sub);
    struct stat info{};
    if (file >= 0 && (fstat(file, &info) || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
                      info.st_size > 16 * 1024 * 1024)) {
      close(file);
      return -1;
    }
    return file;
  }
  return -1;
}
}  // namespace

std::string CleanUtf8(const std::string &text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = text[i];
    size_t n = Utf8Length(c);
    bool ok = n && i + n <= text.size();
    for (size_t k = 1; ok && k < n; ++k)
      ok = (static_cast<unsigned char>(text[i + k]) & 0xc0) == 0x80;
    if (!ok) { out += '?'; ++i; continue; }
    if (n > 1 || c >= 32 || c == '\n') out.append(text, i, n);
    else out += ' ';
    i += n;
  }
  return out;
}

// ---------------------------------------------------------------- state

void App::Reset() {
  Sender send = send_;
  Paths paths = paths_;
  const std::string service = service_;
  for (auto &p : pictures_)
    if (p.second.surface) res_free_surface(p.second.surface);
  for (auto &f : fields_) Wipe(f.value);
  Wipe(compose_);
  *this = App();
  send_ = send;
  paths_ = paths;
  service_ = service;
}

void App::SetNotice(const std::string &text, bool failed) {
  if (text == notice_ && failed == failed_) return;
  notice_ = text;
  failed_ = failed;
  if (failed) keyboard_ = false;
  dirty_ = true;
}

void App::Send(tg::Kind kind, int64_t primary, int64_t secondary, const std::string &text) {
  tg::Message m;
  m.kind = kind;
  m.primary = primary;
  m.secondary = secondary;
  const size_t n = std::min(text.size(), sizeof(m.text) - 1);
  memcpy(m.text, text.data(), n);
  if (send_ && !send_(m)) Toast(service_ + " is not responding");
  memset(m.text, 0, sizeof(m.text));
}

void App::Toast(const std::string &text) {
  toast_ = text;
  toast_until_ = now_ + 4000;
  dirty_ = true;
}

App::Msg *App::FindMessage(int64_t id) {
  for (auto &m : messages_)
    if (m.id == id) return &m;
  return nullptr;
}

App::Chat *App::FindChat(int64_t id) {
  for (auto &c : chats_)
    if (c.id == id) return &c;
  return nullptr;
}

void App::LoadChats() {
  if (loading_chats_) { reload_chats_ = true; return; }
  loading_chats_ = true;
  incoming_chats_.clear();
  Send(tg::Kind::kLoadChats);
}

void App::SetState(tg::AuthState state, const std::string &detail) {
  const bool changed = state != auth_ || fields_.empty();
  auth_ = state;
  detail_ = detail;
  waiting_ = false;
  if (state == tg::AuthState::kReady) {
    screen_ = Screen::kChats;
    for (auto &f : fields_) Wipe(f.value);
    fields_.clear();
    keyboard_ = false;
    error_.clear();
    scroll_ = 0;
    LoadChats();
    return;
  }
  screen_ = Screen::kAuth;
  menu_ = false;
  if (!changed) return;
  for (auto &f : fields_) Wipe(f.value);
  fields_.clear();
  focus_ = 0;
  error_.clear();
  scroll_ = 0;
  switch (state) {
    case tg::AuthState::kNeedConfiguration:
      fields_ = {{"API ID", "", false}, {"API hash", "", false},
                 {"Vault password (4+ characters)", "", true}};
      break;
    case tg::AuthState::kNeedVault: fields_ = {{"Vault password (4+ characters)", "", true}}; break;
    case tg::AuthState::kNeedPhone: fields_ = {{"Phone number, with +country code", "", false}}; break;
    case tg::AuthState::kNeedCode: fields_ = {{"Login code", "", false}}; break;
    case tg::AuthState::kNeedPassword: fields_ = {{"Two-step password", "", true}}; break;
    case tg::AuthState::kNeedEmail: fields_ = {{"Email address", "", false}}; break;
    case tg::AuthState::kNeedEmailCode: fields_ = {{"Email code", "", false}}; break;
    case tg::AuthState::kNeedRegistration:
      fields_ = {{"First name", "", false}, {"Last name", "", false}};
      break;
    default: break;
  }
  keyboard_ = !fields_.empty();
}

void App::Handle(const tg::Message &in) {
  const std::string text(in.text, strnlen(in.text, sizeof(in.text)));
  switch (in.kind) {
    case tg::Kind::kState:
      can_change_vault_ = in.secondary & tg::kFeatureVaultPasswordChange;
      SetState(static_cast<tg::AuthState>(in.value), CleanUtf8(text));
      break;
    case tg::Kind::kStatus:
      if (text == "Message edited") {
        if (Msg *m = FindMessage(edit_sent_)) { m->body = edit_text_; m->wrap_width = 0; }
        edit_sent_ = 0;
      }
      if (screen_ == Screen::kAuth) detail_ = CleanUtf8(text);
      else Toast(CleanUtf8(text));
      break;
    case tg::Kind::kError:
      waiting_ = false;
      if (screen_ == Screen::kAuth) error_ = CleanUtf8(text);
      else Toast(CleanUtf8(text));
      break;
    case tg::Kind::kChat: {
      if (incoming_chats_.size() >= kMaxChats) break;
      auto lines = Split(text);
      Chat c;
      c.id = in.primary;
      c.unread = in.value;
      c.title = CleanUtf8(lines[0]);
      // The preview may itself contain newlines; the avatar path is last.
      if (lines.size() > 2) c.avatar = lines.back();
      for (size_t i = 1; i + 1 < lines.size(); ++i) c.preview += (i > 1 ? " " : "") + lines[i];
      c.preview = CleanUtf8(c.preview);
      incoming_chats_.push_back(c);
      return;  // redraw once, at kChatsDone
    }
    case tg::Kind::kChatsDone:
      loading_chats_ = false;
      chats_.swap(incoming_chats_);
      if (Chat *open = FindChat(chat_)) open->unread = 0;
      if (chats_.empty() && empty_retries_++ < 5) reload_at_ = now_ + 2000;
      if (reload_chats_) { reload_chats_ = false; reload_at_ = now_ + 500; }
      break;
    case tg::Kind::kMessage: {
      const size_t a = text.find('\n');
      const size_t b = a == std::string::npos ? a : text.find('\n', a + 1);
      if (b == std::string::npos) break;
      Msg m;
      m.id = in.secondary;
      m.flags = in.value;
      m.sender = CleanUtf8(text.substr(0, a));
      m.avatar = text.substr(a + 1, b - a - 1);
      m.body = CleanUtf8(text.substr(b + 1));
      const bool history = std::find(history_requests_.begin(), history_requests_.end(),
                                     in.primary) != history_requests_.end();
      if (!history) {
        if (Chat *c = FindChat(in.primary)) {
          c->preview = m.body;
          if (in.primary != chat_ && !(m.flags & 1)) c->unread++;
          const auto at = chats_.begin() + (c - chats_.data());
          std::rotate(chats_.begin(), at, at + 1);  // newest first
        } else if (screen_ != Screen::kAuth) {
          reload_at_ = now_ + 500;
        }
      }
      if (in.primary != chat_) break;
      auto at = std::lower_bound(messages_.begin(), messages_.end(), m.id,
                                 [](const Msg &l, int64_t id) { return l.id < id; });
      if (at != messages_.end() && at->id == m.id) *at = m;
      else messages_.insert(at, m);
      if (messages_.size() > kMaxMessages) messages_.erase(messages_.begin());
      break;
    }
    case tg::Kind::kMessagesDone:
      if (!history_requests_.empty()) history_requests_.pop_front();
      break;
    case tg::Kind::kAttachment: {
      if (in.primary != chat_) break;
      Msg *m = FindMessage(in.secondary);
      auto lines = Split(text);
      if (!m || lines.size() < 4) break;
      m->file = in.value;
      m->name = CleanUtf8(lines[0]);
      m->size = strtoull(lines[1].c_str(), nullptr, 10);
      m->photo = lines[2] == "photo";
      m->preview = lines[3];
      m->wrap_width = 0;
      break;
    }
    case tg::Kind::kFileProgress:
      for (auto &m : messages_)
        if (m.file == static_cast<uint32_t>(in.primary)) m.progress = std::min(99u, in.value);
      break;
    case tg::Kind::kFileReady:
      for (auto &m : messages_)
        if (m.file == static_cast<uint32_t>(in.primary)) { m.progress = 100; m.saved = text; }
      Toast("Saved to " + CleanUtf8(text));
      break;
    case tg::Kind::kPhotoReady:
    case tg::Kind::kAvatarReady: DropImages(text); break;
    case tg::Kind::kMessageStatus:
      if (in.primary == chat_)
        if (Msg *m = FindMessage(in.secondary)) {
          m->flags = (m->flags & ~6u) | ((in.value & 3) << 1);
          if (in.value == 3) Toast("Message could not be sent");
        }
      break;
    case tg::Kind::kMessageDeleted:
      if (in.primary == chat_) {
        messages_.erase(std::remove_if(messages_.begin(), messages_.end(),
                                       [&](const Msg &m) { return m.id == in.secondary; }),
                        messages_.end());
        if (sheet_ == in.secondary) sheet_ = 0;
        if (reply_ == in.secondary) reply_ = 0;
        if (edit_ == in.secondary) { edit_ = 0; compose_.clear(); }
        if (photo_ == in.secondary && screen_ == Screen::kPhoto) screen_ = Screen::kChat;
      }
      break;
    case tg::Kind::kVaultPasswordResult:
      waiting_ = false;
      Toast(CleanUtf8(text));
      if (in.value && screen_ == Screen::kVault) Back();
      break;
    default: break;
  }
  dirty_ = true;
}

void App::Open(int64_t id) {
  Chat *c = FindChat(id);
  if (!c) return;
  c->unread = 0;
  chat_ = id;
  messages_.clear();
  compose_.clear();
  reply_ = edit_ = sheet_ = 0;
  scroll_ = 0;
  screen_ = Screen::kChat;
  history_requests_.push_back(id);
  Send(tg::Kind::kOpenChat, id);
}

void App::Back() {
  keyboard_ = false;
  velocity_ = 0;
  scroll_ = 0;
  if (menu_) { menu_ = false; return; }
  if (sheet_) { sheet_ = 0; return; }
  if (screen_ == Screen::kFiles) {
    if (dir_.empty()) screen_ = Screen::kChat;
    else {
      const size_t slash = dir_.rfind('/');
      dir_ = slash == std::string::npos ? "" : dir_.substr(0, slash);
      ReadDir();
    }
  } else if (screen_ == Screen::kPhoto) {
    screen_ = Screen::kChat;
  } else if (screen_ == Screen::kChat) {
    screen_ = Screen::kChats;
    chat_ = 0;
    messages_.clear();
    Wipe(compose_);
  } else if (screen_ == Screen::kVault) {
    for (auto &f : fields_) Wipe(f.value);
    fields_.clear();
    screen_ = Screen::kChats;
  }
}

void App::ReadDir() {
  entries_.clear();
  const std::string path = paths_.sdcard + (dir_.empty() ? "" : "/" + dir_);
  DIR *d = opendir(path.c_str());
  if (!d) { Toast("Storage is not readable"); return; }
  while (const dirent *e = readdir(d)) {
    if (e->d_name[0] == '.' || entries_.size() >= 2000) continue;
    struct stat info{};
    if (lstat((path + "/" + e->d_name).c_str(), &info)) continue;
    if (!S_ISDIR(info.st_mode) && !S_ISREG(info.st_mode)) continue;
    entries_.push_back({e->d_name, S_ISDIR(info.st_mode), static_cast<uint64_t>(info.st_size)});
  }
  closedir(d);
  std::sort(entries_.begin(), entries_.end(), [](const Entry &a, const Entry &b) {
    return a.dir != b.dir ? a.dir : a.name < b.name;
  });
}

void App::Submit() {
  if (waiting_ || fields_.empty()) return;
  for (size_t i = 0; i < fields_.size(); ++i) {
    const bool optional = auth_ == tg::AuthState::kNeedRegistration && i == 1;
    if (fields_[i].value.empty() && !optional) {
      focus_ = i;
      keyboard_ = true;
      return;
    }
  }
  error_.clear();
  if (screen_ == Screen::kVault) {
    if (fields_[0].value.size() < 8) { Toast("Use at least 8 characters"); return; }
    if (fields_[0].value != fields_[1].value) { Toast("The passwords do not match"); return; }
    Send(tg::Kind::kChangeVaultPassword, 0, 0, fields_[0].value);
  } else {
    const std::string &first = fields_[0].value;
    switch (auth_) {
      case tg::AuthState::kNeedConfiguration: {
        const long id = strtol(first.c_str(), nullptr, 10);
        if (id <= 0 || fields_[1].value.size() < 16 || fields_[2].value.size() < 4) {
          error_ = "Check the API ID, API hash and password";
          return;
        }
        std::string both = fields_[1].value + "\n" + fields_[2].value;
        Send(tg::Kind::kConfigure, id, 0, both);
        Wipe(both);
        break;
      }
      case tg::AuthState::kNeedVault:
        if (first.size() < 4) { error_ = "Use at least 4 characters"; return; }
        Send(tg::Kind::kConfigure, 0, 0, first);
        break;
      case tg::AuthState::kNeedPhone: Send(tg::Kind::kPhone, 0, 0, first); break;
      case tg::AuthState::kNeedCode: Send(tg::Kind::kCode, 0, 0, first); break;
      case tg::AuthState::kNeedPassword: Send(tg::Kind::kPassword, 0, 0, first); break;
      case tg::AuthState::kNeedEmail: Send(tg::Kind::kEmail, 0, 0, first); break;
      case tg::AuthState::kNeedEmailCode: Send(tg::Kind::kEmailCode, 0, 0, first); break;
      case tg::AuthState::kNeedRegistration:
        Send(tg::Kind::kRegister, 0, 0, first + "\n" + fields_[1].value);
        break;
      default: return;
    }
  }
  for (auto &f : fields_)
    if (f.secret) Wipe(f.value);
  waiting_ = true;
}

void App::SendComposer() {
  if (compose_.find_first_not_of(' ') == std::string::npos) return;
  if (edit_) {
    edit_sent_ = edit_;
    edit_text_ = compose_;
    Send(tg::Kind::kEditMessage, chat_, edit_, compose_);
  } else {
    Send(tg::Kind::kSendText, chat_, reply_, compose_);
  }
  compose_.clear();
  reply_ = edit_ = 0;
  scroll_ = 0;
}

void App::Run(Act act, int64_t arg) {
  dirty_ = true;
  switch (act) {
    case Act::kClose: exit_ = true; break;
    case Act::kHideKeyboard: keyboard_ = false; break;
    case Act::kField: focus_ = arg; keyboard_ = true; break;
    case Act::kSubmit: Submit(); break;
    case Act::kOpenChat: keyboard_ = false; Open(arg); break;
    case Act::kBack: Back(); break;
    case Act::kReload: LoadChats(); Toast("Refreshing"); break;
    case Act::kMenu: menu_ = true; confirm_clear_ = false; break;
    case Act::kClear:
      if (!confirm_clear_) { confirm_clear_ = true; break; }
      menu_ = false;
      clear_ = true;
      break;
    case Act::kVaultScreen:
      menu_ = false;
      fields_ = {{"New vault password (8+ characters)", "", true}, {"Repeat it", "", true}};
      focus_ = 0;
      waiting_ = false;
      scroll_ = 0;
      screen_ = Screen::kVault;
      keyboard_ = true;
      break;
    case Act::kBubble: sheet_ = arg; confirm_delete_ = false; keyboard_ = false; break;
    case Act::kCompose: keyboard_ = true; scroll_ = 0; break;
    case Act::kSend: SendComposer(); break;
    case Act::kCancelContext:
      if (edit_) compose_.clear();
      reply_ = edit_ = 0;
      break;
    case Act::kAttach:
      keyboard_ = false;
      dir_.clear();
      scroll_ = 0;
      screen_ = Screen::kFiles;
      ReadDir();
      break;
    case Act::kDir:
      if (arg >= 0 && arg < static_cast<int64_t>(entries_.size())) {
        dir_ += (dir_.empty() ? "" : "/") + entries_[arg].name;
        scroll_ = 0;
        ReadDir();
      }
      break;
    case Act::kFile:
      if (arg >= 0 && arg < static_cast<int64_t>(entries_.size())) {
        const std::string path =
            "/sdcard/" + (dir_.empty() ? "" : dir_ + "/") + entries_[arg].name;
        if (path.size() >= tg::kTextBytes) { Toast("That path is too long"); break; }
        Send(tg::Kind::kSendFile, chat_, reply_, path);
        reply_ = 0;
        screen_ = Screen::kChat;
        scroll_ = 0;
      }
      break;
    case Act::kReply: reply_ = sheet_; edit_ = 0; sheet_ = 0; keyboard_ = true; break;
    case Act::kEdit:
      if (Msg *m = FindMessage(sheet_)) { compose_ = m->body; edit_ = m->id; reply_ = 0; }
      sheet_ = 0;
      keyboard_ = true;
      break;
    case Act::kDelete:
      if (!confirm_delete_) { confirm_delete_ = true; break; }
      Send(tg::Kind::kDeleteMessage, chat_, sheet_);
      sheet_ = 0;
      break;
    case Act::kSave:
      if (Msg *m = FindMessage(arg)) {
        if (m->file && m->progress < 0) {
          m->progress = 0;
          Send(tg::Kind::kDownloadFile, m->file, 0, m->name);
        }
      }
      sheet_ = 0;
      break;
    case Act::kViewPhoto: photo_ = arg; sheet_ = 0; screen_ = Screen::kPhoto; break;
    case Act::kCancelSheet: sheet_ = 0; menu_ = false; break;
    default: break;
  }
}

// ---------------------------------------------------------------- input

void App::TouchDown(int x, int y) {
  touching_ = true;
  dragged_ = velocity_ != 0;  // a tap that stops a fling selects nothing
  velocity_ = carry_ = 0;
  drag_px_ = 0;
  sampled_at_ = now_;
  down_x_ = x;
  down_y_ = last_y_ = y;
}

void App::TouchMove(int x, int y) {
  if (!touching_) return;
  if (abs(y - down_y_) > Px(10) || abs(x - down_x_) > Px(10)) dragged_ = true;
  if (dragged_ && !sheet_ && !menu_) {
    const int dy = y - last_y_;
    const int direction = screen_ == Screen::kChat ? 1 : -1;
    scroll_ = std::max(0, std::min(max_scroll_, scroll_ + direction * dy));
    // Average over real time: several touch events can share one timestamp.
    drag_px_ += direction * dy;
    if (now_ > sampled_at_) {
      const float speed = static_cast<float>(drag_px_) / (now_ - sampled_at_);
      velocity_ = velocity_ == 0 ? speed : 0.7f * speed + 0.3f * velocity_;
      drag_px_ = 0;
      sampled_at_ = now_;
    }
    if (dy) moved_at_ = now_;
    last_y_ = y;
    dirty_ = true;
  }
}

void App::TouchUp() {
  if (!touching_) return;
  touching_ = false;
  // A flick shorter than one clock step: assume one 60 Hz frame.
  if (velocity_ == 0 && drag_px_ != 0) velocity_ = drag_px_ / 16.0f;
  velocity_ = std::max(-8.0f, std::min(8.0f, velocity_));  // px per ms
  // A finger that rested before lifting must not fling with its old speed.
  if (now_ - moved_at_ > 100) velocity_ = 0;
  if (dragged_) return;
  velocity_ = 0;
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    if (down_x_ >= it->x && down_x_ < it->x + it->w && down_y_ >= it->y && down_y_ < it->y + it->h) {
      const Hit hit = *it;
      Run(hit.act, hit.arg);
      return;
    }
  }
}

void App::Key(int ch) {
  std::string *target = nullptr;
  if (screen_ == Screen::kChat) target = &compose_;
  else if ((screen_ == Screen::kAuth || screen_ == Screen::kVault) &&
           focus_ < static_cast<int>(fields_.size()) && !waiting_)
    target = &fields_[focus_].value;
  if (!target) return;
  if (ch == 8 || ch == 127) {
    PopCodepoint(*target);
  } else if (ch == 10 || ch == 13) {
    if (screen_ == Screen::kChat) SendComposer();
    else if (focus_ + 1 < static_cast<int>(fields_.size())) ++focus_;
    else Submit();
  } else if (ch >= 32 && target->size() + 4 < kMaxInput) {
    const uint32_t c = ch;
    if (c < 0x80) {
      *target += static_cast<char>(c);
    } else if (c < 0x800) {
      *target += static_cast<char>(0xc0 | (c >> 6));
      *target += static_cast<char>(0x80 | (c & 63));
    } else if (c < 0x10000 && (c < 0xd800 || c > 0xdfff)) {
      *target += static_cast<char>(0xe0 | (c >> 12));
      *target += static_cast<char>(0x80 | ((c >> 6) & 63));
      *target += static_cast<char>(0x80 | (c & 63));
    }
  }
  dirty_ = true;
}

void App::Tick(long long now) {
  now_ = now;
  // Capped so a stalled frame does not jump the list.
  const long long dt = std::min<long long>(now - ticked_at_, 50);
  ticked_at_ = now;
  if (velocity_ != 0 && !touching_ && dt > 0) {
    // Exponential slow-down worked out from elapsed time, not frame count.
    constexpr float kTau = 250.0f;  // ms
    const float decay = std::exp(-dt / kTau);
    carry_ += velocity_ * kTau * (1 - decay);
    velocity_ *= decay;
    const int step = static_cast<int>(carry_);
    carry_ -= step;
    const int target = scroll_ + step;
    scroll_ = std::max(0, std::min(max_scroll_, target));
    if (scroll_ != target || std::fabs(velocity_) < 0.05f) velocity_ = 0;
    if (step) dirty_ = true;
  }
  if (reload_at_ && now >= reload_at_) {
    reload_at_ = 0;
    LoadChats();
  }
  if (toast_until_ && now >= toast_until_) {
    toast_until_ = 0;
    toast_.clear();
    dirty_ = true;
  }
}

// ---------------------------------------------------------------- drawing

void App::Color(uint32_t rgb, int alpha) {
  gr_color(rgb >> 16, (rgb >> 8) & 255, rgb & 255, alpha);
}

void App::Fill(int x, int y, int w, int h, uint32_t rgb) {
  if (w <= 0 || h <= 0) return;
  Color(rgb);
  gr_fill(x, y, w, h);
}

// Corners come from small circle surfaces that are made once and kept.
void App::Round(int x, int y, int w, int h, int r, uint32_t rgb) {
  static std::map<std::pair<int, uint32_t>, gr_surface> circles;
  r = std::min(r, std::min(w, h) / 2);
  if (r < 2) { Fill(x, y, w, h, rgb); return; }
  gr_surface &c = circles[{r, rgb}];
  if (!c) c = gr_render_circle(r, rgb >> 16, (rgb >> 8) & 255, rgb & 255, 255);
  Fill(x + r, y, w - 2 * r, h, rgb);
  Fill(x, y + r, r, h - 2 * r, rgb);
  Fill(x + w - r, y + r, r, h - 2 * r, rgb);
  if (!c) return;
  gr_blit(c, 0, 0, r, r, x, y);
  gr_blit(c, r + 1, 0, r, r, x + w - r, y);
  gr_blit(c, 0, r + 1, r, r, x, y + h - r);
  gr_blit(c, r + 1, r + 1, r, r, x + w - r, y + h - r);
}

void App::Line(int x0, int y0, int x1, int y1, int width) {
  gr_line(x0, y0, x1, y1, std::max(1, width));
}

int App::Width(const std::string &text, void *font) {
  if (text.empty() || !font) return 0;
  if (widths_.size() > 8000) widths_.clear();
  std::string key(reinterpret_cast<const char *>(&font), sizeof(font));
  key += text;
  const auto found = widths_.find(key);
  if (found != widths_.end()) return found->second;
  const int width = std::max(0, twrpTruetype::gr_ttf_measureEx(text.c_str(), font));
  widths_.emplace(std::move(key), width);
  return width;
}

int App::Height(void *font) {
  return font ? twrpTruetype::gr_ttf_getMaxFontHeight(font) : Px(20);
}

void App::Text(int x, int y, const std::string &text, void *font, uint32_t rgb, int max_width) {
  if (text.empty() || max_width <= 0 || !font) return;
  Color(rgb);
  gr_textEx_scaleW(x, y, text.c_str(), font, max_width, TOP_LEFT, 0);
}

std::string App::Fit(const std::string &text, void *font, int max_width) {
  std::string s = text.substr(0, 200);
  std::replace(s.begin(), s.end(), '\n', ' ');
  s = CleanUtf8(s);
  if (Width(s, font) <= max_width) return s;
  while (!s.empty() && Width(s + "...", font) > max_width) PopCodepoint(s);
  return s + "...";
}

std::vector<std::string> App::Wrap(const std::string &text, void *font, int max_width) {
  std::vector<std::string> out;
  const int space = std::max(1, Width("a a", font) - Width("aa", font));
  for (const std::string &paragraph : Split(text)) {
    std::string line;
    int used = 0;
    size_t at = 0;
    while (at <= paragraph.size() && out.size() < 200) {
      size_t end = paragraph.find(' ', at);
      if (end == std::string::npos) end = paragraph.size();
      std::string word = paragraph.substr(at, end - at);
      at = end + 1;
      int width = word.size() < 80 ? Width(word, font) : max_width + 1;
      if (!line.empty() && used + space + width <= max_width) {
        line += " " + word;
        used += space + width;
      } else {
        if (!line.empty()) out.push_back(line);
        line.clear();
        used = 0;
        if (width <= max_width) {
          line = word;
          used = width;
        } else {  // break a long word between characters
          for (size_t i = 0; i < word.size() && out.size() < 200;) {
            const size_t n = std::max<size_t>(1, Utf8Length(word[i]));
            const std::string one = word.substr(i, n);
            const int ow = Width(one, font);
            if (used + ow > max_width && !line.empty()) {
              out.push_back(line);
              line.clear();
              used = 0;
            }
            line += one;
            used += ow;
            i += n;
          }
        }
      }
    }
    out.push_back(line);
  }
  return out;
}

void App::Add(int x, int y, int w, int h, Act act, int64_t arg) {
  hits_.push_back({x, y, w, h, act, arg});
}

void App::Button(int x, int y, int w, int h, const std::string &label, Act act, int64_t arg,
                 uint32_t rgb) {
  Round(x, y, w, h, Px(10), rgb);
  const std::string s = Fit(label, fonts_.body, w - Px(12));
  Text(x + (w - Width(s, fonts_.body)) / 2, y + (h - Height(fonts_.body)) / 2, s, fonts_.body,
       kText, w);
  Add(x, y, w, h, act, arg);
}

void *App::Image(const std::string &path, int w, int h, int mode) {
  if (path.empty() || w <= 0 || h <= 0) return nullptr;
  const std::string key = path + "|" + std::to_string(w) + "x" + std::to_string(h) +
                          "m" + std::to_string(mode);
  auto found = pictures_.find(key);
  if (found != pictures_.end() &&
      (found->second.surface || now_ - found->second.tried < 2000))
    return found->second.surface;
  if (pictures_.size() > 150) {
    for (auto &p : pictures_)
      if (p.second.surface) res_free_surface(p.second.surface);
    pictures_.clear();
  }
  Picture &picture = pictures_[key];
  picture.tried = now_;
  const int fd = OpenPicture(paths_.state, path);
  if (fd >= 0) {
    gr_surface out = nullptr;
    if (res_load_photo_fd(fd, w, h, mode, &out) == 0) picture.surface = out;
    close(fd);
  }
  return picture.surface;
}

void App::DropImages(const std::string &path) {
  const std::string prefix = path + "|";
  for (auto it = pictures_.begin(); it != pictures_.end();) {
    if (it->first.compare(0, prefix.size(), prefix)) { ++it; continue; }
    if (it->second.surface) res_free_surface(it->second.surface);
    it = pictures_.erase(it);
  }
}

void App::Avatar(int x, int y, int size, int64_t id, const std::string &title,
                 const std::string &path) {
  if (void *picture = Image(path, size, size, 1)) {
    gr_blit(picture, 0, 0, size, size, x, y);
    return;
  }
  const uint32_t color = kAvatarColors[static_cast<uint64_t>(id < 0 ? -(id + 1) : id) % 8];
  Round(x, y, size, size, size / 2, color);
  std::string initials;
  bool start = true;
  int count = 0;
  for (size_t i = 0; i < title.size() && count < 2;) {
    const size_t n = std::max<size_t>(1, Utf8Length(title[i]));
    if (title[i] == ' ') start = true;
    else if (start) {
      initials += title.substr(i, n);
      ++count;
      start = false;
    }
    i += n;
  }
  Text(x + (size - Width(initials, fonts_.small)) / 2, y + (size - Height(fonts_.small)) / 2,
       initials, fonts_.small, kText, size);
}

void App::Header(const std::string &title, const std::string &subtitle, Act left) {
  const int bar = Px(56), cx = x_ + Px(24), cy = y_ + bar / 2, k = Px(8);
  Fill(x_, y_, w_, bar, kBar);
  Color(kText);
  if (left == Act::kClose) {
    Line(cx - k, cy - k, cx + k, cy + k, Px(2));
    Line(cx - k, cy + k, cx + k, cy - k, Px(2));
  } else {
    Line(cx - k, cy, cx + k, cy, Px(2));
    Line(cx - k, cy, cx, cy - k, Px(2));
    Line(cx - k, cy, cx, cy + k, Px(2));
  }
  Add(x_, y_, Px(52), bar, left);
  const int tx = x_ + Px(60), tw = w_ - Px(160);
  if (subtitle.empty()) {
    Text(tx, cy - Height(fonts_.title) / 2, Fit(title, fonts_.title, tw), fonts_.title, kText, tw);
  } else {
    const int total = Height(fonts_.body) + Height(fonts_.small);
    Text(tx, cy - total / 2, Fit(title, fonts_.body, tw), fonts_.body, kText, tw);
    Text(tx, cy - total / 2 + Height(fonts_.body), Fit(subtitle, fonts_.small, tw), fonts_.small,
         kDim, tw);
  }
}

void App::Draw(int x, int y, int w, int h, const Fonts &fonts) {
  x_ = x;
  y_ = y;
  w_ = std::max(w, 1);
  // Never lay out below the panel: the message bar sits at the bottom edge.
  h = std::min(h, gr_fb_height() - y);
  h_ = h;
  if (fonts.title != fonts_.title || fonts.body != fonts_.body || fonts.small != fonts_.small)
    widths_.clear();
  fonts_ = fonts;
  hits_.clear();
  if (w <= 0 || h <= 0) return;
  gr_clip(x, y, w, h);
  Fill(x, y, w, h, kBg);
  // With the keyboard up, the bottom strip holds the arrow that pulls it down.
  const int strip = keyboard_ ? Px(44) : 0;
  h_ -= strip;
  if (!notice_.empty()) {
    max_scroll_ = 0;
    Header(service_, "", Act::kClose);
    int ty = y_ + Px(90);
    for (const auto &line : Wrap(notice_, fonts_.body, w_ - Px(40))) {
      Text(x_ + Px(20), ty, line, fonts_.body, failed_ ? kRed : kText, w_ - Px(40));
      ty += Height(fonts_.body);
    }
  } else {
    switch (screen_) {
      case Screen::kAuth:
      case Screen::kVault: DrawAuth(); break;
      case Screen::kChats: DrawChats(); break;
      case Screen::kChat: DrawChat(); break;
      case Screen::kFiles: DrawFiles(); break;
      case Screen::kPhoto: DrawPhoto(); break;
    }
    if (sheet_ && screen_ == Screen::kChat) DrawSheet();
    if (menu_ && screen_ == Screen::kChats) DrawMenu();
  }
  if (!toast_.empty()) {
    const auto lines = Wrap(toast_, fonts_.small, w_ - Px(56));
    const int th = static_cast<int>(lines.size()) * Height(fonts_.small) + Px(16);
    int ty = y_ + Px(64);
    Round(x_ + Px(16), ty, w_ - Px(32), th, Px(10), 0x2b3a4a);
    ty += Px(8);
    for (const auto &line : lines) {
      Text(x_ + Px(28), ty, line, fonts_.small, kText, w_ - Px(56));
      ty += Height(fonts_.small);
    }
  }
  if (strip) {
    const int top = y_ + h_, cx = x_ + Px(44), cy = top + strip / 2;
    gr_clip(x, top, w, strip);
    Fill(x, top, w, strip, kBar);
    for (int i = -Px(10); i <= Px(10); ++i)
      Fill(cx + i, cy + Px(5) - std::abs(i), Px(2), Px(3), kText);
    Add(x_, top, Px(88), strip, Act::kHideKeyboard);
  }
  gr_noclip();
}

void App::DrawAuth() {
  const bool vault = screen_ == Screen::kVault;
  Header(vault ? "Vault password" : service_, "", vault ? Act::kBack : Act::kClose);
  const int left = x_ + Px(20), width = w_ - Px(40);
  const int top = y_ + Px(56), view = h_ - Px(56);
  gr_clip(x_, top, w_, view);
  int ty = top + Px(16) - scroll_;
  auto paragraph = [&](const std::string &text, uint32_t color) {
    if (text.empty()) return;
    for (const auto &line : Wrap(text, fonts_.body, width)) {
      Text(left, ty, line, fonts_.body, color, width);
      ty += Height(fonts_.body);
    }
    ty += Px(8);
  };
  const bool link = !vault && auth_ == tg::AuthState::kConfirmElsewhere &&
                    detail_.compare(0, 7, "sgnl://") == 0;
  if (link) {
    paragraph("On your phone open Signal, then Settings, Linked devices, and scan this code.", kText);
    const foxqr::Code code = foxqr::Encode(detail_);
    const int cell = code.size ? std::min(width, view - Px(120)) / (code.size + 8) : 0;
    if (cell > 0) {
      const int side = cell * (code.size + 8), qx = left + (width - side) / 2;
      Fill(qx, ty, side, side, 0xffffff);
      for (int j = 0; j < code.size; ++j)
        for (int i = 0; i < code.size; ++i)
          if (code.At(i, j)) Fill(qx + (i + 4) * cell, ty + (j + 4) * cell, cell, cell, 0x000000);
      ty += side + Px(8);
    } else {
      paragraph("The link code could not be drawn.", kRed);
    }
  } else if (!vault) {
    paragraph(detail_, kText);
    if (auth_ == tg::AuthState::kConfirmElsewhere)
      paragraph("Confirm this login from Telegram on another device.", kDim);
  }
  paragraph(error_, kRed);
  for (size_t i = 0; i < fields_.size(); ++i) {
    const Field &f = fields_[i];
    Text(left, ty, Fit(f.label, fonts_.small, width), fonts_.small,
         static_cast<int>(i) == focus_ ? kAccent : kDim, width);
    ty += Height(fonts_.small) + Px(2);
    const int box = std::max(Px(44), Height(fonts_.body) + Px(12));
    Round(left, ty, width, box, Px(8), kBar);
    std::string shown = f.secret ? std::string(std::min<size_t>(f.value.size(), 32), '*') : f.value;
    while (!shown.empty() && Width(shown, fonts_.body) > width - Px(24)) {
      size_t n = 1;
      while (n < shown.size() && (static_cast<unsigned char>(shown[n]) & 0xc0) == 0x80) ++n;
      shown.erase(0, n);
    }
    Text(left + Px(12), ty + (box - Height(fonts_.body)) / 2, shown, fonts_.body, kText,
         width - Px(24));
    if (static_cast<int>(i) == focus_)
      Fill(left + Px(13) + Width(shown, fonts_.body), ty + Px(10), Px(2), box - Px(20), kAccent);
    Add(left, ty, width, box, Act::kField, i);
    ty += box + Px(12);
  }
  if (!fields_.empty()) {
    const int bh = std::max(Px(48), Height(fonts_.body) + Px(14));
    Button(left, ty, width, bh, waiting_ ? "Please wait" : "Continue",
           waiting_ ? Act::kNone : Act::kSubmit, 0, waiting_ ? 0x56677a : kBlue);
    ty += bh;
  }
  max_scroll_ = std::max(0, ty + scroll_ + Px(16) - (top + view));
  scroll_ = std::min(scroll_, max_scroll_);
  gr_clip(x_, y_, w_, h_);
}

void App::DrawChats() {
  const int bar = Px(56);
  Header(service_, "", Act::kClose);
  // menu button and reload arrow
  int bx = x_ + w_ - Px(48);
  for (int i = -1; i <= 1; ++i)
    Round(bx + Px(22), y_ + bar / 2 + i * Px(7) - Px(2), Px(4), Px(4), Px(2), kText);
  Add(bx, y_, Px(48), bar, Act::kMenu);
  bx -= Px(48);
  // three quarters of a ring with an arrow head
  const int cx = bx + Px(24), cy = y_ + bar / 2;
  static const int kRing[][2] = {{8, -4}, {4, -8}, {-2, -9}, {-7, -6}, {-9, 0}, {-7, 6},
                                 {-2, 9}, {4, 8}, {8, 4}};
  Color(kText);
  for (size_t i = 1; i < sizeof(kRing) / sizeof(kRing[0]); ++i)
    Line(cx + Px(kRing[i - 1][0]), cy + Px(kRing[i - 1][1]), cx + Px(kRing[i][0]),
         cy + Px(kRing[i][1]), Px(2));
  Line(cx + Px(8), cy - Px(4), cx + Px(9), cy - Px(10), Px(2));
  Line(cx + Px(8), cy - Px(4), cx + Px(2), cy - Px(4), Px(2));
  Add(bx, y_, Px(48), bar, Act::kReload);

  const int top = y_ + bar, view = h_ - bar;
  const int row = std::max(Px(72), Height(fonts_.body) + Height(fonts_.small) + Px(16));
  max_scroll_ = std::max(0, static_cast<int>(chats_.size()) * row - view);
  scroll_ = std::min(scroll_, max_scroll_);
  gr_clip(x_, top, w_, view);
  if (chats_.empty())
    Text(x_ + Px(20), top + Px(20), loading_chats_ ? "Loading chats..." : "No chats yet",
         fonts_.body, kDim, w_);
  for (size_t i = scroll_ / row; i < chats_.size(); ++i) {
    const int ry = top + static_cast<int>(i) * row - scroll_;
    if (ry >= top + view) break;
    const Chat &c = chats_[i];
    const int size = Px(54), tx = x_ + Px(12) + size + Px(12);
    Avatar(x_ + Px(12), ry + (row - size) / 2, size, c.id, c.title, c.avatar);
    const int block = Height(fonts_.body) + Height(fonts_.small);
    const int ty = ry + (row - block) / 2;
    const int tw = x_ + w_ - Px(12) - tx;
    Text(tx, ty, Fit(c.title, fonts_.body, tw), fonts_.body, kText, tw);
    int badge = 0;
    if (c.unread) {
      const std::string n = c.unread > 999 ? "999+" : std::to_string(c.unread);
      badge = std::max(Px(22), Width(n, fonts_.small) + Px(12));
      const int by = ty + Height(fonts_.body);
      Round(x_ + w_ - Px(12) - badge, by, badge, Height(fonts_.small), Px(12), kBlue);
      Text(x_ + w_ - Px(12) - (badge + Width(n, fonts_.small)) / 2, by, n, fonts_.small, kText,
           badge);
      badge += Px(8);
    }
    Text(tx, ty + Height(fonts_.body), Fit(c.preview, fonts_.small, tw - badge), fonts_.small, kDim,
         tw - badge);
    Fill(tx, ry + row - 1, x_ + w_ - tx, 1, 0x101921);
    const int hy = std::max(ry, top), hh = std::min(ry + row, top + view) - hy;
    Add(x_, hy, w_, hh, Act::kOpenChat, c.id);
  }
  gr_clip(x_, y_, w_, h_);
}

int App::MessageHeight(Msg &m, int max_width, bool group) {
  const int inner = max_width - Px(24);
  const bool placeholder = m.file && (m.body == "Photo" || m.body == "Document" ||
                                      m.body == "Video" || m.body == "Audio" ||
                                      m.body == "Voice message");
  if (m.wrap_width != inner) {
    m.lines = placeholder ? std::vector<std::string>() : Wrap(m.body, fonts_.body, inner);
    m.wrap_width = inner;
  }
  int h = Px(16) + static_cast<int>(m.lines.size()) * Height(fonts_.body);
  if (group && !(m.flags & 1)) h += Height(fonts_.small);
  if (m.photo) h += Px(160) + Px(4);
  else if (m.file) h += Height(fonts_.body) + Height(fonts_.small) + Px(4);
  if (m.flags & 1) h += Px(14);  // delivery ticks
  return h;
}

void App::DrawChat() {
  const Chat *c = FindChat(chat_);
  const std::string title = c ? c->title : "Chat";
  Header(title, "", Act::kBack);

  // Composer, from the bottom up.
  const int bar = std::max(Px(56), Height(fonts_.body) + Px(20));
  const int cy = y_ + h_ - bar;
  const int strip = (reply_ || edit_) ? Height(fonts_.small) + Px(12) : 0;
  const int top = y_ + Px(56), view = cy - strip - top;

  bool group = false;  // more than one person, or a sender that is not the title
  for (const auto &m : messages_)
    if (!(m.flags & 1) && m.sender != title) group = true;

  const int max_width = w_ * 78 / 100;
  std::vector<int> heights;
  int total = Px(8);
  for (auto &m : messages_) {
    heights.push_back(MessageHeight(m, max_width, group));
    total += heights.back() + Px(6);
  }
  max_scroll_ = std::max(0, total - view);
  scroll_ = std::min(scroll_, max_scroll_);

  gr_clip(x_, top, w_, std::max(0, view));
  if (messages_.empty()) {
    const bool loading = !history_requests_.empty();
    Text(x_ + Px(20), top + Px(20), loading ? "Loading..." : "No messages", fonts_.body, kDim, w_);
  }
  int by = top + view - Px(2) + scroll_;
  for (int i = static_cast<int>(messages_.size()) - 1; i >= 0; --i) {
    Msg &m = messages_[i];
    const int mh = heights[i];
    by -= mh + Px(6);
    if (by >= top + view) continue;
    if (by + mh <= top) break;
    const bool out = m.flags & 1;
    int content = out ? Px(40) : 0;
    for (const auto &line : m.lines) content = std::max(content, Width(line, fonts_.body));
    if (group && !out) content = std::max(content, Width(Fit(m.sender, fonts_.small, max_width - Px(24)), fonts_.small));
    if (m.photo) content = std::max(content, Px(220));
    else if (m.file)
      content = std::max(content, std::max(Width(Fit(m.name, fonts_.body, max_width - Px(24)), fonts_.body), Px(150)));
    const int bw = std::min(max_width, content + Px(24));
    const int bx = out ? x_ + w_ - Px(8) - bw : x_ + Px(8);
    Round(bx, by, bw, mh, Px(16), out ? kOut : kIn);
    const int hy = std::max(by, top), hh = std::min(by + mh, top + view) - hy;
    Add(bx, hy, bw, hh, Act::kBubble, m.id);

    int ty = by + Px(8);
    if (group && !out) {
      Text(bx + Px(12), ty, Fit(m.sender, fonts_.small, bw - Px(24)), fonts_.small, kAccent,
           bw - Px(24));
      ty += Height(fonts_.small);
    }
    if (m.photo) {
      const int pw = std::min(Px(220), bw - Px(24)), ph = Px(160);
      void *picture = Image(m.preview, pw, ph, 0);
      if (picture) {
        gr_blit(picture, 0, 0, pw, ph, bx + Px(12), ty);
      } else {
        Fill(bx + Px(12), ty, pw, ph, 0x34495e);
        Text(bx + Px(12) + (pw - Width("Photo", fonts_.small)) / 2,
             ty + (ph - Height(fonts_.small)) / 2, "Photo", fonts_.small, kMeta, pw);
      }
      const int vy = std::max(ty, top), vh = std::min(ty + ph, top + view) - vy;
      if (vh > 0) Add(bx + Px(12), vy, pw, vh, Act::kViewPhoto, m.id);
      ty += ph + Px(4);
    } else if (m.file) {
      Text(bx + Px(12), ty, Fit(m.name, fonts_.body, bw - Px(24)), fonts_.body, kText, bw - Px(24));
      ty += Height(fonts_.body);
      std::string status = Size(m.size);
      if (m.progress >= 100) status += " - saved";
      else if (m.progress >= 0) status += " - " + std::to_string(m.progress) + "%";
      else status += " - tap to save";
      Text(bx + Px(12), ty, Fit(status, fonts_.small, bw - Px(24)), fonts_.small, kMeta,
           bw - Px(24));
      ty += Height(fonts_.small) + Px(4);
    }
    for (const auto &line : m.lines) {
      Text(bx + Px(12), ty, line, fonts_.body, kText, bw - Px(24));
      ty += Height(fonts_.body);
    }
    if (out) {
      const int status = (m.flags >> 1) & 3;
      const int rx = bx + bw - Px(14), my = ty + Px(7), s = Px(4);
      Color(status == 3 ? kRed : status == 2 ? 0x8fd0ff : kMeta);
      if (status == 3) {
        Line(rx - 2 * s, my - s, rx, my + s, Px(2));
        Line(rx - 2 * s, my + s, rx, my - s, Px(2));
      } else if (status == 0) {
        Line(rx - s, my - s, rx - s, my, Px(2));  // still sending: a clock hand
        Line(rx - s, my, rx, my, Px(2));
      } else {
        for (int t = 0; t < status; ++t) {
          const int ox = rx - t * Px(6);
          Line(ox - 2 * s, my, ox - s, my + s, Px(2));
          Line(ox - s, my + s, ox + s / 2, my - s, Px(2));
        }
      }
    }
  }
  gr_clip(x_, y_, w_, h_);

  if (strip) {
    const Msg *m = FindMessage(edit_ ? edit_ : reply_);
    const int sy = cy - strip;
    Fill(x_, sy, w_, strip, kBar);
    Fill(x_ + Px(12), sy + Px(6), Px(3), strip - Px(12), kAccent);
    const std::string what =
        std::string(edit_ ? "Editing: " : "Reply: ") + (m ? m->body : "");
    Text(x_ + Px(22), sy + Px(6), Fit(what, fonts_.small, w_ - Px(80)), fonts_.small, kAccent,
         w_ - Px(80));
    const int kx = x_ + w_ - Px(24), ky = sy + strip / 2, k = Px(6);
    Color(kDim);
    Line(kx - k, ky - k, kx + k, ky + k, Px(2));
    Line(kx - k, ky + k, kx + k, ky - k, Px(2));
    Add(x_ + w_ - Px(52), sy, Px(52), strip, Act::kCancelContext);
  }

  Fill(x_, cy, w_, bar, kBar);
  const int mid = cy + bar / 2, k = Px(9);
  Color(kDim);
  if (service_ != "Signal") {
    Line(x_ + Px(24) - k, mid, x_ + Px(24) + k, mid, Px(2));
    Line(x_ + Px(24), mid - k, x_ + Px(24), mid + k, Px(2));
  }
  if (service_ != "Signal") Add(x_, cy, Px(48), bar, Act::kAttach);
  const int tx = x_ + Px(52), tw = w_ - Px(104);
  std::string shown = compose_;
  while (!shown.empty() && Width(shown, fonts_.body) > tw - Px(6)) {
    size_t n = 1;
    while (n < shown.size() && (static_cast<unsigned char>(shown[n]) & 0xc0) == 0x80) ++n;
    shown.erase(0, n);
  }
  const int ty = mid - Height(fonts_.body) / 2;
  if (compose_.empty()) Text(tx, ty, "Message", fonts_.body, kDim, tw);
  else Text(tx, ty, shown, fonts_.body, kText, tw);
  if (keyboard_)
    Fill(tx + Width(shown, fonts_.body) + 1, mid - Px(11), Px(2), Px(22), kAccent);
  Add(tx, cy, tw, bar, Act::kCompose);
  const int sx = x_ + w_ - Px(26);
  Color(compose_.empty() ? kDim : kAccent);
  Line(sx - Px(10), mid - Px(9), sx + Px(10), mid, Px(2));
  Line(sx + Px(10), mid, sx - Px(10), mid + Px(9), Px(2));
  Line(sx - Px(10), mid + Px(9), sx - Px(6), mid, Px(2));
  Line(sx - Px(6), mid, sx - Px(10), mid - Px(9), Px(2));
  Line(sx - Px(6), mid, sx + Px(10), mid, Px(2));
  Add(x_ + w_ - Px(52), cy, Px(52), bar, Act::kSend);
}

void App::DrawSheet() {
  Msg *m = FindMessage(sheet_);
  // The Signal worker cannot reply, edit or delete yet.
  if (!m || service_ == "Signal") { sheet_ = 0; return; }
  struct Item { std::string label; Act act; uint32_t color; };
  std::vector<Item> items;
  items.push_back({"Reply", Act::kReply, kBlue});
  if ((m->flags & 1) && !m->file && ((m->flags >> 3) & 1))
    items.push_back({"Edit", Act::kEdit, kBlue});
  if (m->photo) items.push_back({"View photo", Act::kViewPhoto, kBlue});
  if (m->file && m->progress < 0) items.push_back({"Save to storage", Act::kSave, kBlue});
  if (m->flags & 1)
    items.push_back({confirm_delete_ ? "Tap again to delete for everyone" : "Delete", Act::kDelete,
                     0x8b3a3a});
  items.push_back({"Cancel", Act::kCancelSheet, 0x3a4756});
  const int bh = std::max(Px(48), Height(fonts_.body) + Px(14));
  const int sh = static_cast<int>(items.size()) * (bh + Px(8)) + Px(8);
  hits_.clear();
  Add(x_, y_, w_, h_, Act::kCancelSheet);
  int ty = y_ + h_ - sh;
  Fill(x_, ty, w_, sh, kBar);
  Add(x_, ty, w_, sh, Act::kNone);
  ty += Px(8);
  for (const auto &item : items) {
    Button(x_ + Px(12), ty, w_ - Px(24), bh, item.label, item.act, sheet_, item.color);
    ty += bh + Px(8);
  }
}

void App::DrawMenu() {
  struct Item { std::string label; Act act; uint32_t color; };
  std::vector<Item> items;
  if (can_change_vault_) items.push_back({"Change vault password", Act::kVaultScreen, kBlue});
  items.push_back({confirm_clear_ ? "Tap again to clear" : "Clear message cache", Act::kClear,
                   confirm_clear_ ? 0x8b3a3au : kBlue});
  items.push_back({"Cancel", Act::kCancelSheet, 0x3a4756});
  const int width = w_ - Px(40);
  const auto note = Wrap("Clearing keeps your login and saved files. You will enter the vault "
                         "password again. Secret chat history cannot be fetched back.",
                         fonts_.small, width);
  const int bh = std::max(Px(48), Height(fonts_.body) + Px(14));
  const int nh = static_cast<int>(note.size()) * Height(fonts_.small) + Px(12);
  const int sh = static_cast<int>(items.size()) * (bh + Px(8)) + nh + Px(8);
  hits_.clear();
  Add(x_, y_, w_, h_, Act::kCancelSheet);
  int ty = y_ + h_ - sh;
  Fill(x_, ty, w_, sh, kBar);
  Add(x_, ty, w_, sh, Act::kNone);
  ty += Px(8);
  for (const auto &line : note) {
    Text(x_ + Px(20), ty, line, fonts_.small, kDim, width);
    ty += Height(fonts_.small);
  }
  ty += Px(12);
  for (const auto &item : items) {
    Button(x_ + Px(12), ty, w_ - Px(24), bh, item.label, item.act, 0, item.color);
    ty += bh + Px(8);
  }
}

void App::DrawFiles() {
  Header("Send a file", "/sdcard" + (dir_.empty() ? "" : "/" + dir_), Act::kBack);
  const int top = y_ + Px(56), view = h_ - Px(56);
  const int row = std::max(Px(56), Height(fonts_.body) + Height(fonts_.small) + Px(10));
  max_scroll_ = std::max(0, static_cast<int>(entries_.size()) * row - view);
  scroll_ = std::min(scroll_, max_scroll_);
  gr_clip(x_, top, w_, view);
  if (entries_.empty()) Text(x_ + Px(20), top + Px(20), "Empty folder", fonts_.body, kDim, w_);
  for (size_t i = scroll_ / row; i < entries_.size(); ++i) {
    const int ry = top + static_cast<int>(i) * row - scroll_;
    if (ry >= top + view) break;
    const Entry &e = entries_[i];
    const int tx = x_ + Px(20), tw = w_ - Px(40);
    const std::string name = CleanUtf8(e.name) + (e.dir ? "/" : "");
    const int block = Height(fonts_.body) + (e.dir ? 0 : Height(fonts_.small));
    const int ty = ry + (row - block) / 2;
    Text(tx, ty, Fit(name, fonts_.body, tw), fonts_.body, e.dir ? kAccent : kText, tw);
    if (!e.dir) Text(tx, ty + Height(fonts_.body), Size(e.size), fonts_.small, kDim, tw);
    Fill(tx, ry + row - 1, tw, 1, kBar);
    const int hy = std::max(ry, top), hh = std::min(ry + row, top + view) - hy;
    Add(x_, hy, w_, hh, e.dir ? Act::kDir : Act::kFile, i);
  }
  gr_clip(x_, y_, w_, h_);
}

void App::DrawPhoto() {
  Msg *m = FindMessage(photo_);
  Header("Photo", "", Act::kBack);
  max_scroll_ = 0;
  if (!m) return;
  const int bh = std::max(Px(48), Height(fonts_.body) + Px(14));
  const int pw = w_, ph = std::max(0, h_ - Px(56) - bh - Px(24));
  if (void *picture = Image(m->preview, pw, ph, 2)) {
    gr_blit(picture, 0, 0, pw, ph, x_, y_ + Px(56));
  } else {
    Text(x_ + Px(20), y_ + Px(90), "No preview yet", fonts_.body, kDim, w_);
  }
  std::string label = "Save to storage";
  if (m->progress >= 100) label = "Saved";
  else if (m->progress >= 0) label = "Saving " + std::to_string(m->progress) + "%";
  Button(x_ + Px(12), y_ + h_ - bh - Px(12), w_ - Px(24), bh, label, Act::kSave, m->id);
}

}  // namespace foxtg
