#!/usr/bin/env python3
"""CPU/GPU overlap. usage: apply.py <bootable/recovery>
Needs the GPU renderer patch first. Writes nothing unless every anchor matches."""
import re, sys
from pathlib import Path

rec = Path(sys.argv[1]).resolve()
files = {}

def load(p):
    if p not in files:
        files[p] = (rec / p).read_text()
    return files[p]

def edit(p, old, new, count=1):
    s = load(p)
    if s.count(old) != count:
        sys.exit(f"::error::{p}: expected {count}x {old!r}, found {s.count(old)}")
    files[p] = s.replace(old, new)

R, H, G = "minuitwrp/gpu/recorder.cpp", "minuitwrp/gpu/recorder.hpp", "minuitwrp/graphics.cpp"
if "ofgpu_wait" in load(R):
    sys.exit("already applied")

edit(H, "bool ofgpu_present(int buffer);\n", """bool ofgpu_present(int buffer);
// Returns once the frame is sent. done() runs on another thread when the GPU has
// finished. buffer() is asked only after the previous done() has returned.
bool ofgpu_present_async(int (*buffer)(), void (*done)());
// Waits for the frame in flight. False if the worker is gone.
bool ofgpu_wait();
""")

edit(R, "#include <math.h>\n", "#include <math.h>\n#include <mutex>\n#include <thread>\n#include <time.h>\n#include <stdlib.h>\n")
# record into private memory: the worker may still be reading the arena
edit(R, "  uint8_t* arena = nullptr;\n", """  uint8_t* arena = nullptr;
  uint8_t* shadow = nullptr;  // the frame being recorded
  std::thread pending;        // waits for the frame on the GPU
  bool pending_ok = true;
  double waited = 0;
  int frames = 0;
""")
edit(R, "void shutdown_worker() {\n", """std::recursive_mutex frame_lock;

void shutdown_worker() {
  if (g.pending.joinable()) g.pending.join();
  free(g.shadow);
  g.shadow = nullptr;
""")

# talking to the worker, no longer tied to the arena's cache state
old = load(R)
a = old.index("bool transact(Request& r) {")
b = old.index("Command* push(Cmd cmd, uint32_t texture) {")
files[R] = old[:a] + r'''bool send_request(Request& r) {
  r.magic = kMagic;
  return send(g.sock, &r, sizeof(r), MSG_NOSIGNAL) == sizeof(r);
}

bool receive_reply(int sock) {
  Reply reply{};
  ssize_t n;
  do n = recv(sock, &reply, sizeof(reply), 0);
  while (n < 0 && errno == EINTR);
  return n == sizeof(reply) && reply.magic == kMagic && reply.ok;
}

bool fail() {
  printf("ofgpu: worker failed or timed out, using the CPU renderer\n");
  shutdown_worker();
  return false;
}

bool transact(Request& r) {
  if (g.sock < 0) return false;
  return (send_request(r) && receive_reply(g.sock)) || fail();
}

// Only while no frame is in flight.
void publish() {
  arena_sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
  memcpy(g.arena, g.shadow, g.count * sizeof(Command));
  memcpy(g.arena + kCmdBytes, g.shadow + kCmdBytes, g.staging - kCmdBytes);
  arena_sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);
}

Request frame_request(int present, bool readback) {
  Request r{};
  r.op = static_cast<uint32_t>(Op::kSubmit);
  r.commands = g.count;
  r.present = present;
  r.readback = readback;
  publish();
  g.count = 0;
  g.staging = kCmdBytes;
  return r;
}

double monotonic_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}

bool submit(int present, bool readback) {
  std::lock_guard<std::recursive_mutex> lock(frame_lock);
  if (!ofgpu_wait()) return false;
  Request r = frame_request(present, readback);
  return transact(r);
}

''' + old[b:]

edit(R, "reinterpret_cast<Command*>(g.arena) + g.count++", "reinterpret_cast<Command*>(g.shadow) + g.count++")
edit(R, "memcpy(g.arena + offset + y * w * bpp, src + y * row, w * bpp);", "memcpy(g.shadow + offset + y * w * bpp, src + y * row, w * bpp);")
edit(R, "  g.arena = static_cast<uint8_t*>(mapped);\n", """  g.arena = static_cast<uint8_t*>(mapped);
  g.shadow = static_cast<uint8_t*>(malloc(kArenaBytes));  // pages are used only when written
  g.pending_ok = true;
""")
edit(R, "  else close(arena);\n  arena_sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);\n", "  else close(arena);\n")
edit(R, "  if (g.pid < 0 || !transact(r)) {", "  if (!g.shadow || g.pid < 0 || !transact(r)) {")
edit(R, "void ofgpu_stop() {\n  if (g.sock >= 0) {", "void ofgpu_stop() {\n  std::lock_guard<std::recursive_mutex> lock(frame_lock);\n  if (ofgpu_wait()) {")
edit(R, "bool ofgpu_present(int buffer) { return g.sock >= 0 && submit(buffer, false); }\n", r'''bool ofgpu_present(int buffer) { return g.sock >= 0 && submit(buffer, false); }

bool ofgpu_wait() {
  std::lock_guard<std::recursive_mutex> lock(frame_lock);
  if (g.pending.joinable()) {
    g.pending.join();
    if (!g.pending_ok) return fail();
  }
  return g.sock >= 0;
}

bool ofgpu_present_async(int (*buffer)(), void (*done)()) {
  std::lock_guard<std::recursive_mutex> lock(frame_lock);
  const double before = monotonic_ms();
  if (!ofgpu_wait()) return false;
  g.waited += monotonic_ms() - before;
  if (++g.frames == 180) {
    printf("ofgpu: CPU waited %.1f ms per frame for the GPU\n", g.waited / g.frames);
    g.frames = 0;
    g.waited = 0;
  }
  Request r = frame_request(buffer(), false);
  if (!send_request(r)) return fail();
  const int sock = g.sock;
  g.pending = std::thread([sock, done] {
    g.pending_ok = receive_reply(sock);
    if (g.pending_ok) done();
  });
  return true;
}
''')
edit(R, """  if (g.sock < 0 || !submit(-1, true)) return false;
  for (int y""", """  std::lock_guard<std::recursive_mutex> lock(frame_lock);
  if (g.sock < 0 || !submit(-1, true)) return false;
  arena_sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
  for (int y""")
edit(R, """           static_cast<size_t>(g.width) * 4);
  return true;""", """           static_cast<size_t>(g.width) * 4);
  arena_sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);
  return true;""")

edit(G, """        if (ofgpu_present(drm_gpu_back_buffer()))
            drm_gpu_present();
        else
            gr_gpu_fallback();""", """        if (!ofgpu_present_async(drm_gpu_back_buffer, drm_gpu_present))
            gr_gpu_fallback();""")
# blanking must not race the flip made by the waiting thread
s = load(G)
files[G], n = re.subn(r'^(void gr_fb_blank\(bool \w+\)\s*\{\n)', r'\1    ofgpu_wait();\n', s, flags=re.M)
if n != 1:
    sys.exit(f"::error::{G}: gr_fb_blank not found")

for p, s in files.items():
    (rec / p).write_text(s)
print("foxoverlap: patched recorder and graphics.cpp")
