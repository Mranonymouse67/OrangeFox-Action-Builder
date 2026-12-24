// SPDX-License-Identifier: Apache-2.0
#include "host.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace foxweb {
bool Host::Start(const std::string &runtime, const char *jail) {
  Stop();
  struct stat root{};
  if (lstat(runtime.c_str(), &root) || !S_ISDIR(root.st_mode) || root.st_uid != geteuid()) {
    status_ = "The browser runtime folder is not private."; return false;
  }
  int frame = memfd_create("fox-browser-pixels", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  int channels[2] = {-1, -1};
  if (frame < 0 || ftruncate(frame, kSharedBytes) ||
      fcntl(frame, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) ||
      socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channels)) {
    if (frame >= 0) close(frame);
    status_ = "Could not create the browser display channel."; return false;
  }
  void *mapped = mmap(nullptr, kSharedBytes, PROT_READ, MAP_SHARED, frame, 0);
  // Duplicate above the child's fixed descriptors so dup2 cannot clobber them.
  const int child_frame = fcntl(frame, F_DUPFD_CLOEXEC, 10);
  const int child_control = fcntl(channels[1], F_DUPFD_CLOEXEC, 10);
  close(frame); close(channels[1]);
  pid_t child = -1;
  if (mapped != MAP_FAILED && child_frame >= 0 && child_control >= 0) child = fork();
  if (!child) {
    if (dup2(child_frame, 3) < 0 || dup2(child_control, 4) < 0) _exit(78);
    execl(jail, "fox-browser-jail", runtime.c_str(), static_cast<char *>(nullptr));
    _exit(78);
  }
  if (child_frame >= 0) close(child_frame);
  if (child_control >= 0) close(child_control);
  if (child < 0) {
    if (mapped != MAP_FAILED) munmap(mapped, kSharedBytes);
    close(channels[0]);
    status_ = "Could not start the browser process."; return false;
  }
  pid_ = child; control_ = channels[0]; shared_ = static_cast<uint8_t *>(mapped);
  status_ = "Starting browser";
  return true;
}

void Host::Stop() {
  if (control_ >= 0) close(control_);
  control_ = -1;
  if (pid_ >= 0) {
    int status = 0;
    pid_t result = waitpid(pid_, &status, WNOHANG);
    if (!result) kill(pid_, SIGTERM);
    // The jail supervisor needs time to kill the tree and remove its cgroups.
    for (int attempt = 0; !result && attempt < 300; ++attempt) {
      usleep(20000);
      result = waitpid(pid_, &status, WNOHANG);
      if (result < 0 && errno == EINTR) result = 0;
    }
    if (!result) {
      kill(pid_, SIGKILL);
      while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
    }
    pid_ = -1;
  }
  if (shared_) munmap(shared_, kSharedBytes);
  shared_ = nullptr;
  sequence_ = 0; pending_ = false; keyboard_ = 0;
  downloads_.clear();
  history_.clear(); notice_.clear();
  back_ = forward_ = false; progress_ = 100; ++revision_;
}

void Host::Fail(const char *reason) { Stop(); status_ = reason; }

void Host::CancelDownloads() {
  const auto running = downloads_;
  for (const auto &d : running) CancelDownload(d.first);
}

void Host::CancelDownload(uint32_t id) {
  if (downloads_.count(id)) Send(Kind::kDownloadCancel, 0, 0, 0, "", id);
}

Download &Host::Record(uint32_t id, const char *name) {
  for (auto &d : history_)
    if (d.id == id) return d;
  if (history_.size() >= 32) history_.erase(history_.begin());
  history_.push_back(Download{id, name, 0, 0});
  return history_.back();
}

bool Host::Send(Kind kind, int x, int y, uint32_t value, const char *text, uint32_t sequence) {
  if (control_ < 0 || !text) return false;
  Message message; message.kind = kind; message.x = x; message.y = y; message.value = value;
  message.sequence = sequence;
  if (strlen(text) >= sizeof(message.text)) return false;
  memcpy(message.text, text, strlen(text) + 1);
  if (!Valid(message, false)) return false;
  if (send(control_, &message, sizeof(message), MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof(message))
    return true;
  Fail("Browser input channel stopped responding.");
  return false;
}

void Host::Acknowledge() {
  if (!pending_ || control_ < 0) return;
  Message ack; ack.kind = Kind::kAck; ack.sequence = sequence_;
  if (send(control_, &ack, sizeof(ack), MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof(ack)) {
    Fail("Browser input channel stopped responding.");
    return;
  }
  pending_ = false;
}

bool Host::Poll() {
  bool changed = false;
  for (int i = 0; i < 256 && control_ >= 0; ++i) {
    Message message;
    const auto count = recv(control_, &message, sizeof(message), MSG_DONTWAIT | MSG_TRUNC);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
    if (count < 0 && errno == EINTR) continue;
    if (count != sizeof(message) || !Valid(message, true)) {
      Fail("Browser stopped. See /tmp/recovery.log"); return false;
    }
    if (message.kind == Kind::kFrame) {
      if (pending_ || message.sequence != sequence_ + 1) {
        Fail("Browser frame sequence mismatch."); return false;
      }
      sequence_ = message.sequence;
      pending_ = true; changed = true;
    } else if (message.kind == Kind::kDownloadStarted ||
               message.kind == Kind::kDownloadProgress) {
      downloads_[message.sequence] = message.x;
      Record(message.sequence, message.text).percent = message.x;
      ++revision_;
    } else if (message.kind == Kind::kDownloadFinished) {
      downloads_.erase(message.sequence);
      Record(message.sequence, message.text).state = 1;
      ++revision_;
      // Hand the file to Android (media_rw), as AERA does.
      const std::string name = message.text;
      if (!name.empty() && name != "." && name != ".." && name.find('/') == std::string::npos) {
        const int file = open(("/sdcard/@FOX_DOWNLOAD_DIR@/" + name).c_str(),
                              O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (file >= 0) {
          if (fchown(file, 1023, 1023) || fchmod(file, 0664)) {}
          close(file);
        }
      }
    } else if (message.kind == Kind::kDownloadFailed ||
               message.kind == Kind::kDownloadCancelled) {
      downloads_.erase(message.sequence);
      Record(message.sequence, message.text).state = message.kind == Kind::kDownloadFailed ? 2 : 3;
      ++revision_;
    } else if (message.kind == Kind::kBrowsingDataCleared ||
               message.kind == Kind::kBrowsingDataFailed) {
      notice_ = message.text;
      ++revision_;
    } else if (message.kind == Kind::kKeyboardShow) {
      keyboard_ = 1;
    } else if (message.kind == Kind::kKeyboardHide) {
      keyboard_ = -1;
    } else if (message.kind == Kind::kStatus || message.kind == Kind::kError) {
      status_ = message.text;
      if (message.kind == Kind::kStatus) {
        progress_ = message.value;
        back_ = message.x;
        forward_ = message.y;
      }
      ++revision_;
    }
  }
  return changed;
}
}  // namespace foxweb
