// SPDX-License-Identifier: Apache-2.0
// Launcher and IPC session for the isolated browser worker. Adapted from
// AERA Recovery's launcher.cpp and session.cpp (audio and download UI removed).
#pragma once
#include "protocol.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <sys/types.h>
#include <vector>

namespace foxweb {
struct Download {
  uint32_t id = 0;
  std::string name;
  int percent = 0;
  int state = 0;  // 0 running, 1 saved, 2 failed, 3 cancelled
};

class Host {
 public:
  Host() = default;
  ~Host() { Stop(); }
  Host(const Host &) = delete;
  Host &operator=(const Host &) = delete;
  bool Start(const std::string &runtime,
             const char *jail = "/system/bin/fox-browser-jail");
  void Stop();
  bool Running() const { return control_ >= 0; }
  // Nonblocking. Returns true when a new frame is waiting in Pixels().
  bool Poll();
  const uint8_t *Pixels() const {
    return shared_ && sequence_ ? shared_ + FrameSlot(sequence_) * kFrameBytes : nullptr;
  }
  // Call after the frame was copied; lets the worker publish the next one.
  void Acknowledge();
  bool Send(Kind kind, int x = 0, int y = 0, uint32_t value = 0, const char *text = "",
            uint32_t sequence = 0);
  const std::string &Status() const { return status_; }
  // Running downloads: id -> percent.
  const std::map<uint32_t, int> &Downloads() const { return downloads_; }
  void CancelDownloads();
  void CancelDownload(uint32_t id);
  // This session's downloads, oldest first.
  const std::vector<Download> &History() const { return history_; }
  bool CanBack() const { return back_; }
  bool CanForward() const { return forward_; }
  int Progress() const { return progress_; }
  // Result of the last "clear site data" request.
  const std::string &Notice() const { return notice_; }
  // Bumped whenever anything other than a frame changes.
  uint32_t Revision() const { return revision_; }
  // +1 the page wants a keyboard, -1 hide it, 0 no change since last call.
  int TakeKeyboard() { const int k = keyboard_; keyboard_ = 0; return k; }
 private:
  void Fail(const char *reason);
  std::map<uint32_t, int> downloads_;
  Download &Record(uint32_t id, const char *name);
  std::vector<Download> history_;
  std::string notice_;
  bool back_ = false, forward_ = false;
  int progress_ = 100;
  uint32_t revision_ = 0;
  pid_t pid_ = -1;
  int control_ = -1;
  uint8_t *shared_ = nullptr;
  uint32_t sequence_ = 0;
  bool pending_ = false;
  int keyboard_ = 0;
  std::string status_;
};
}  // namespace foxweb
