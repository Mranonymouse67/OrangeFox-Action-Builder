// Stands in for the GPU worker: logs every command, replies ok.
#include <cstdio>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include "protocol.hpp"
using namespace ofgpu;
int main() {
  auto* a = static_cast<char*>(mmap(nullptr, kArenaBytes, PROT_READ | PROT_WRITE, MAP_SHARED, kArenaFd, 0));
  FILE* log = fopen("/tmp/ofgpu.log", "w");
  Request r;
  while (recv(kSockFd, &r, sizeof(r), 0) == sizeof(r) && r.op != uint32_t(Op::kQuit)) {
    if (r.present == 1 && r.op == uint32_t(Op::kSubmit) && r.commands == 0) return 3;  // "crash"
    const Command* c = reinterpret_cast<Command*>(a);
    for (uint32_t i = 0; i < (r.op == uint32_t(Op::kSubmit) ? r.commands : 0); ++i) {
      if (c[i].cmd == Cmd::kDraw)
        fprintf(log, "draw tex=%u flags=%u clip=%d,%d,%d,%d origin=%g,%g\n", c[i].texture,
                c[i].draw.flags, c[i].draw.clip[0], c[i].draw.clip[1], c[i].draw.clip[2],
                c[i].draw.clip[3], c[i].draw.origin[0], c[i].draw.origin[1]);
      else if (c[i].cmd == Cmd::kUpload) fprintf(log, "upload %u %ux%u\n", c[i].texture, c[i].upload.width, c[i].upload.height);
      else fprintf(log, "free %u\n", c[i].texture);
    }
    fflush(log);
    Reply reply{kMagic, 1};
    send(kSockFd, &reply, sizeof(reply), 0);
  }
  return 0;
}
