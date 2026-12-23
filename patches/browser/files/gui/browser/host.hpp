// SPDX-License-Identifier: Apache-2.0
// Launcher and IPC session for the isolated browser worker. Adapted from
// AERA Recovery's launcher.cpp and session.cpp (audio and download UI removed).
#pragma once
#include "protocol.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <sys/types.h>

namespace foxweb {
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
  bool Send(Kind kind, int x = 0, int y = 0, uint32_t value = 0, const char *text = "");
  const std::string &Status() const { return status_; }
  // Running downloads: id -> percent.
  const std::map<uint32_t, int> &Downloads() const { return downloads_; }
  void CancelDownloads();
  // +1 the page wants a keyboard, -1 hide it, 0 no change since last call.
  int TakeKeyboard() { const int k = keyboard_; keyboard_ = 0; return k; }
 private:
  void Fail(const char *reason);
  std::map<uint32_t, int> downloads_;
  pid_t pid_ = -1;
  int control_ = -1;
  uint8_t *shared_ = nullptr;
  uint32_t sequence_ = 0;
  bool pending_ = false;
  int keyboard_ = 0;
  std::string status_;
};
}  // namespace foxweb
