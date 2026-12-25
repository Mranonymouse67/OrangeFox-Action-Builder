// Starts the Telegram worker (through the jail) and exchanges packets with it.
#pragma once
#include <string>
#include <sys/types.h>
#include <vector>
#include "protocol.hpp"

namespace foxtg {
class Host {
 public:
  ~Host() { Stop(); }
  // argv[0] is the program; the child gets the channel on fd 4.
  bool Start(const std::vector<std::string> &argv);
  void Stop();
  bool Running() const { return control_ >= 0; }
  bool Send(const aera::telegram::Message &message);
  // 1: a message was read. 0: nothing waiting. -1: the worker is gone.
  int Receive(aera::telegram::Message &message);

 private:
  pid_t pid_ = -1;
  int control_ = -1;
};
}  // namespace foxtg
