#include <atomic>
#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include "recorder.hpp"
static std::atomic<int> flips{0};
static int buffer() { return flips & 1; }
static void done() { ++flips; }
static double ms() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }
int main(int, char** argv) {
  int fds[2] = {open("/dev/null", O_RDWR), open("/dev/null", O_RDWR)};
  GGLContext* gl = ofgpu_start(argv[1], 1080, 2460, 4320, false, fds);
  assert(gl);
  const int frames = 50;
  const double start = ms();
  for (int i = 0; i < frames; ++i) {
    gl->recti(gl, i, 0, i + 100, 100);   // differs every frame
    usleep(8000);                        // "CPU work"
    assert(ofgpu_present_async(buffer, done));
  }
  assert(ofgpu_wait());
  const double each = (ms() - start) / frames;
  printf("8 ms CPU + 8 ms GPU per frame: %.1f ms\n", each);
  assert(flips == frames && each < 12);   // 16 ms or more without overlap
  ofgpu_stop();
  puts("ok");
}
