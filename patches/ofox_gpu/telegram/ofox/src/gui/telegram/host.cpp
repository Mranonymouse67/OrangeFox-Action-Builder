#include "host.hpp"
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace tg = aera::telegram;

namespace foxtg {
bool Host::Start(const std::vector<std::string> &argv) {
  Stop();
  if (argv.empty()) return false;
  int channel[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel)) return false;
  // Duplicate above the child's fixed descriptor so dup2 clears CLOEXEC.
  const int child_end = fcntl(channel[1], F_DUPFD_CLOEXEC, 10);
  close(channel[1]);
  std::vector<char *> args;
  for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
  args.push_back(nullptr);
  const pid_t child = child_end < 0 ? -1 : fork();
  if (!child) {
    if (dup2(child_end, 4) < 0) _exit(78);
    execv(args[0], args.data());
    _exit(78);
  }
  if (child_end >= 0) close(child_end);
  if (child < 0) { close(channel[0]); return false; }
  pid_ = child;
  control_ = channel[0];
  return true;
}

void Host::Stop() {
  if (control_ >= 0) {
    // Ask first, so TDLib can close its database.
    tg::Message bye;
    bye.kind = tg::Kind::kClose;
    send(control_, &bye, sizeof(bye), MSG_DONTWAIT | MSG_NOSIGNAL);
  }
  int status = 0;
  pid_t result = 0;
  for (int i = 0; pid_ >= 0 && !result && i < 150; ++i) {
    // Keep draining: a worker blocked in send() would never see kClose.
    tg::Message discard;
    while (control_ >= 0 && recv(control_, &discard, sizeof(discard), MSG_DONTWAIT) > 0) {}
    result = waitpid(pid_, &status, WNOHANG);
    if (result < 0 && errno == EINTR) result = 0;
    if (!result) usleep(20000);
  }
  if (control_ >= 0) close(control_);
  control_ = -1;
  if (pid_ >= 0 && !result) {
    kill(pid_, SIGTERM);
    for (int i = 0; !result && i < 300; ++i) {
      usleep(20000);
      result = waitpid(pid_, &status, WNOHANG);
      if (result < 0 && errno == EINTR) result = 0;
    }
    if (!result) {
      kill(pid_, SIGKILL);
      while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
    }
  }
  pid_ = -1;
}

bool Host::Send(const tg::Message &message) {
  return control_ >= 0 && tg::Valid(message, false) &&
         send(control_, &message, sizeof(message), MSG_DONTWAIT | MSG_NOSIGNAL) ==
             static_cast<ssize_t>(sizeof(message));
}

int Host::Receive(tg::Message &message) {
  if (control_ < 0) return -1;
  ssize_t count;
  do count = recv(control_, &message, sizeof(message), MSG_DONTWAIT | MSG_TRUNC);
  while (count < 0 && errno == EINTR);
  if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
  if (count != static_cast<ssize_t>(sizeof(message)) || !tg::Valid(message, true)) {
    Stop();
    return -1;
  }
  return 1;
}
}  // namespace foxtg
