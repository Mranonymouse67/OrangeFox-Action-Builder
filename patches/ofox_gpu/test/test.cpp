#include <cassert>
#include <cstdio>
#include <fstream>
#include <string>
#include <fcntl.h>
#include "recorder.hpp"
static std::string slurp() { std::ifstream f("/tmp/ofgpu.log"); return {std::istreambuf_iterator<char>(f), {}}; }
static int count(const std::string& s, const std::string& what) {
  int n = 0; for (size_t p = 0; (p = s.find(what, p)) != std::string::npos; ++p) ++n; return n; }
int main(int, char** argv) {
  int fds[2] = {open("/dev/null", O_RDWR), open("/dev/null", O_RDWR)};
  GGLContext* gl = ofgpu_start(argv[1], 1080, 2400, 4320, false, fds);
  assert(gl);
  const GGLclampx red[4] = {65536, 1, 1, 65536};
  gl->color4xv(gl, red);
  gl->disable(gl, GGL_BLEND);
  gl->scissor(gl, 0, 0, 100, 100);
  gl->enable(gl, GGL_SCISSOR_TEST);
  gl->recti(gl, 50, 50, 200, 200);            // clipped to 100
  gl->recti(gl, 500, 500, 600, 600);          // fully clipped: dropped
  gl->disable(gl, GGL_SCISSOR_TEST);
  gl->enable(gl, GGL_BLEND);
  static unsigned char pixels[16 * 16 * 4];
  GGLSurface s{}; s.width = s.height = s.stride = 16; s.data = pixels; s.format = GGL_PIXEL_FORMAT_RGBA_8888;
  gl->bindTexture(gl, &s);
  gl->enable(gl, GGL_TEXTURE_2D);
  gl->texCoord2i(gl, -10, -20);
  gl->recti(gl, 10, 20, 26, 36);
  gl->recti(gl, 10, 20, 26, 36);              // same texture: no second upload
  ofgpu_forget(pixels);
  gl->recti(gl, 10, 20, 26, 36);              // same address again: fresh upload
  assert(ofgpu_present(0));
  const std::string log = slurp();
  fputs(log.c_str(), stdout);
  assert(log.find("draw tex=0 flags=0 clip=50,50,100,100") != std::string::npos);
  assert(count(log, "draw tex=0") == 1);
  assert(count(log, "upload") == 2 && count(log, "free") == 1);
  assert(log.find("origin=10,20") != std::string::npos);
  ofgpu_round_rect(100, 200, 300, 80, 32, 3);
  assert(ofgpu_present(0));
  assert(slurp().find("flags=" + std::to_string(8u | 16u | (32u << 8) | (3u << 20)) + " clip=100,200,400,280 origin=100,200") != std::string::npos);
  static unsigned char a8[8 * 8], b8[8 * 8];
  GGLSurface ga{}; ga.width = ga.height = ga.stride = 8; ga.data = a8; ga.format = GGL_PIXEL_FORMAT_A_8;
  GGLSurface gb = ga; gb.data = b8;
  gl->enable(gl, GGL_TEXTURE_2D);
  gl->bindTexture(gl, &ga); gl->texCoord2i(gl, -30, -40); gl->recti(gl, 30, 40, 38, 48);
  gl->bindTexture(gl, &gb); gl->texCoord2i(gl, -50, -40); gl->recti(gl, 50, 40, 58, 48);
  assert(ofgpu_present(0));
  assert(count(slurp(), "draw tex=2") == 2);                  // one texture for both
  assert(slurp().find("origin=42,40") != std::string::npos);  // second glyph sits at x=8
  assert(!ofgpu_present(1));                  // worker dies: reported, not hung
  assert(!ofgpu_alive());
  gl->recti(gl, 0, 0, 5, 5);                  // later calls are harmless
  ofgpu_forget(pixels);
  puts("ALL PASS");
}
