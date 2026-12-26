// A worker whose "GPU" needs 8 ms a frame. Checks the arena stays put meanwhile.
#include <cstring>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include "protocol.hpp"
using namespace ofgpu;
int main() {
  auto* a = static_cast<char*>(mmap(nullptr, kArenaBytes, PROT_READ | PROT_WRITE, MAP_SHARED, kArenaFd, 0));
  Request r;
  while (recv(kSockFd, &r, sizeof(r), 0) == sizeof(r) && r.op != uint32_t(Op::kQuit)) {
    uint32_t ok = 1;
    if (r.op == uint32_t(Op::kSubmit)) {
      static char copy[4096];
      const size_t n = r.commands * sizeof(Command) < sizeof(copy) ? r.commands * sizeof(Command) : sizeof(copy);
      memcpy(copy, a, n);
      usleep(8000);
      ok = !memcmp(copy, a, n);
    }
    Reply reply{kMagic, ok};
    send(kSockFd, &reply, sizeof(reply), 0);
  }
}
