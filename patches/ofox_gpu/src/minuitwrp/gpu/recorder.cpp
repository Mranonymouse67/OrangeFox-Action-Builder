#include "recorder.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif
#include <string.h>
#include <string>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>

using namespace ofgpu;

namespace {
constexpr size_t kMaxCommands = kCmdBytes / sizeof(Command);
constexpr size_t kCacheBytes = 96u << 20;
constexpr size_t kCacheEntries = 1500;
constexpr uint32_t kStreamTexture = 1;
constexpr uint32_t kAtlasTexture = 2;   // all small glyphs, so text can be one draw
constexpr uint32_t kAtlasSize = 2048, kGlyphMax = 160;

struct Texture {
  uint32_t id, width, height, stride, format;
  size_t bytes;
  uint64_t used;
  uint32_t ax, ay;                      // position in the atlas
};

struct State {
  GGLContext gl;  // the callbacks use g directly
  int sock = -1;
  pid_t pid = -1;
  uint8_t* arena = nullptr;
  int arena_dmabuf = -1;  // kept open for cache syncs; -1: plain memfd
  bool texels = false;    // this batch has texels the GPU reads from the arena
  uint32_t count = 0;
  size_t staging = kCmdBytes;
  int width = 0, height = 0;
  float color[4] = {1, 1, 1, 1};
  bool blend = true, texturing = false, scissoring = false;
  int scissor[4] = {0, 0, 0, 0};
  int s = 0, t = 0;
  const GGLSurface* bound = nullptr;
  std::unordered_map<const void*, Texture> textures;
  size_t cached = 0;
  uint32_t next_id = kAtlasTexture + 1;
  uint32_t shelf_x = 0, shelf_y = 0, shelf_h = 0;
  int slide = 0;
  bool grab = false;
  uint64_t tick = 0;
} g;

void shutdown_worker() {
  if (g.sock >= 0) close(g.sock);
  g.sock = -1;
  if (g.pid > 0) {
    kill(g.pid, SIGKILL);
    waitpid(g.pid, nullptr, 0);
  }
  g.pid = -1;
  if (g.arena) munmap(g.arena, kArenaBytes);
  g.arena = nullptr;
  if (g.arena_dmabuf >= 0) close(g.arena_dmabuf);
  g.arena_dmabuf = -1;
  g.textures.clear();
  g.cached = 0;
  g.shelf_x = g.shelf_y = g.shelf_h = 0;
}

// CPU cache maintenance around the GPU reading the arena directly. It covers all
// 48 MB, so only batches with texels do it: the worker reads commands on the CPU.
void arena_sync(uint64_t flags) {
  if (g.arena_dmabuf < 0) return;
  dma_buf_sync s{flags};
  ioctl(g.arena_dmabuf, DMA_BUF_IOCTL_SYNC, &s);
}

// A dma-buf arena lets the worker's GPU copy texels from it without another
// CPU copy. Returns -1 where there is no dma heap.
int dmabuf_arena() {
  struct HeapAlloc {  // struct dma_heap_allocation_data, absent from older headers
    uint64_t len;
    uint32_t fd, fd_flags;
    uint64_t heap_flags;
  } a{kArenaBytes, 0, O_RDWR | O_CLOEXEC, 0};
  const int heap = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
  if (heap < 0) return -1;
  const int failed = ioctl(heap, _IOWR('H', 0, HeapAlloc), &a);
  close(heap);
  return failed ? -1 : static_cast<int>(a.fd);
}

bool transact(Request& r) {
  if (g.sock < 0) return false;
  r.magic = kMagic;
  Reply reply{};
  ssize_t n = -1;
  const bool sync = g.texels;
  g.texels = false;
  if (sync) arena_sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);
  if (send(g.sock, &r, sizeof(r), MSG_NOSIGNAL) == sizeof(r)) {
    do n = recv(g.sock, &reply, sizeof(reply), 0);
    while (n < 0 && errno == EINTR);
  }
  if (sync) arena_sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
  if (n == sizeof(reply) && reply.magic == kMagic && reply.ok) return true;
  printf("ofgpu: worker failed or timed out, using the CPU renderer\n");
  shutdown_worker();
  return false;
}

bool submit(int present, bool readback) {
  Request r{};
  r.op = static_cast<uint32_t>(Op::kSubmit);
  r.commands = g.count;
  r.present = present;
  r.readback = readback;
  r.slide = g.slide;
  r.grab = g.grab;
  g.count = 0;
  g.staging = kCmdBytes;
  return transact(r);
}

Command* push(Cmd cmd, uint32_t texture) {
  if (g.sock < 0) return nullptr;
  if (g.count == kMaxCommands && !submit(-1, false)) return nullptr;
  Command* c = reinterpret_cast<Command*>(g.arena) + g.count++;
  memset(c, 0, sizeof(*c));
  c->cmd = cmd;
  c->texture = texture;
  return c;
}

// Copies texels into the arena. They are read once, here, not on every draw.
bool upload(uint32_t id, const uint8_t* src, uint32_t w, uint32_t h, size_t row, uint32_t format,
            uint32_t x = 0, uint32_t y0 = 0, uint32_t full = 0) {
  const size_t bpp = format == kA8 ? 1 : 4;
  const size_t bytes = static_cast<size_t>(w) * h * bpp;
  if (bytes > kArenaBytes - kCmdBytes) return false;
  size_t offset = (g.staging + 15) & ~static_cast<size_t>(15);
  if (offset + bytes > kArenaBytes) {
    if (!submit(-1, false)) return false;
    offset = kCmdBytes;
  }
  Command* c = push(Cmd::kUpload, id);
  if (!c) return false;
  for (uint32_t y = 0; y < h; ++y)
    memcpy(g.arena + offset + y * w * bpp, src + y * row, w * bpp);
  c->upload = {w, h, format, static_cast<uint32_t>(offset), x, y0, full, full};
  g.staging = offset + bytes;
  g.texels = true;
  return true;
}

void forget(std::unordered_map<const void*, Texture>::iterator it) {
  if (it->second.id == kAtlasTexture) {  // the space returns when the atlas restarts
    g.textures.erase(it);
    return;
  }
  push(Cmd::kFree, it->second.id);
  // push() may have shut the worker down, which already emptied the map.
  if (g.sock < 0) return;
  g.cached -= it->second.bytes;
  g.textures.erase(it);
}

// Shelf packer. When full: draw what refers to it, then start over.
bool atlas_place(uint32_t w, uint32_t h, uint32_t* x, uint32_t* y) {
  if (g.shelf_x + w > kAtlasSize) {
    g.shelf_y += g.shelf_h;
    g.shelf_x = g.shelf_h = 0;
  }
  if (g.shelf_y + h > kAtlasSize) {
    if (!submit(-1, false)) return false;
    for (auto it = g.textures.begin(); it != g.textures.end();)
      it = it->second.id == kAtlasTexture ? g.textures.erase(it) : std::next(it);
    g.shelf_x = g.shelf_y = g.shelf_h = 0;
  }
  *x = g.shelf_x;
  *y = g.shelf_y;
  g.shelf_x += w;
  g.shelf_h = std::max(g.shelf_h, h);
  return true;
}

const Texture* texture_for(const GGLSurface* s) {
  if (!s || !s->data || !s->width || !s->height) return nullptr;
  uint32_t format;
  switch (s->format) {
    case GGL_PIXEL_FORMAT_A_8: format = kA8; break;
    case GGL_PIXEL_FORMAT_BGRA_8888: format = kBGRA; break;
    case GGL_PIXEL_FORMAT_RGBA_8888:
    case GGL_PIXEL_FORMAT_RGBX_8888: format = kRGBA; break;
    default: return nullptr;
  }
  auto it = g.textures.find(s->data);
  if (it != g.textures.end()) {
    Texture& t = it->second;
    if (t.width == s->width && t.height == s->height && t.format == format &&
        t.stride == static_cast<uint32_t>(s->stride)) {
      t.used = ++g.tick;
      return &t;
    }
    forget(it);
  }
  if (format == kA8 && s->width <= kGlyphMax && s->height <= kGlyphMax) {
    Texture t{kAtlasTexture, s->width, s->height, static_cast<uint32_t>(s->stride), format, 0, ++g.tick, 0, 0};
    if (!atlas_place(t.width, t.height, &t.ax, &t.ay) ||
        !upload(kAtlasTexture, s->data, t.width, t.height, t.stride, format, t.ax, t.ay, kAtlasSize))
      return nullptr;
    return &(g.textures[s->data] = t);
  }
  const size_t bpp = format == kA8 ? 1 : 4;
  const size_t bytes = static_cast<size_t>(s->width) * s->height * bpp;
  while (!g.textures.empty() &&
         (g.cached + bytes > kCacheBytes || g.textures.size() >= kCacheEntries)) {
    auto oldest = std::min_element(g.textures.begin(), g.textures.end(),
        [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
    forget(oldest);
  }
  const uint32_t id = g.next_id++;
  if (!upload(id, s->data, s->width, s->height, static_cast<size_t>(s->stride) * bpp, format))
    return nullptr;
  g.cached += bytes;
  Texture t{id, s->width, s->height, static_cast<uint32_t>(s->stride), format, bytes, ++g.tick, 0, 0};
  return &(g.textures[s->data] = t);
}

void quad(const float p[8], uint32_t texture, uint32_t flags, float ox, float oy,
          float sx, float sy) {
  int clip[4] = {0, 0, g.width, g.height};
  if (g.scissoring) {
    clip[0] = std::max(clip[0], g.scissor[0]);
    clip[1] = std::max(clip[1], g.scissor[1]);
    clip[2] = std::min(clip[2], g.scissor[0] + g.scissor[2]);
    clip[3] = std::min(clip[3], g.scissor[1] + g.scissor[3]);
  }
  // Clip to the quad's bounds too, so the damage rectangle stays small.
  clip[0] = std::max(clip[0], static_cast<int>(floorf(std::min({p[0], p[2], p[4], p[6]}))));
  clip[1] = std::max(clip[1], static_cast<int>(floorf(std::min({p[1], p[3], p[5], p[7]}))));
  clip[2] = std::min(clip[2], static_cast<int>(ceilf(std::max({p[0], p[2], p[4], p[6]}))));
  clip[3] = std::min(clip[3], static_cast<int>(ceilf(std::max({p[1], p[3], p[5], p[7]}))));
  if (clip[0] >= clip[2] || clip[1] >= clip[3]) return;
  Command* c = push(Cmd::kDraw, texture);
  if (!c) return;
  memcpy(c->draw.p, p, sizeof(c->draw.p));
  memcpy(c->draw.color, g.color, sizeof(g.color));
  c->draw.origin[0] = ox;
  c->draw.origin[1] = oy;
  c->draw.scale[0] = sx;
  c->draw.scale[1] = sy;
  memcpy(c->draw.clip, clip, sizeof(clip));
  c->draw.flags = flags;
}

void rect(int l, int t, int r, int b, uint32_t texture, uint32_t flags, float ox, float oy,
          float sx = 1, float sy = 1) {
  const float p[8] = {float(l), float(t), float(r), float(t),
                      float(l), float(b), float(r), float(b)};
  quad(p, texture, flags, ox, oy, sx, sy);
}

// ---- GGLContext callbacks: only what minuitwrp calls ----
void cb_recti(void*, GGLint l, GGLint t, GGLint r, GGLint b) {
  uint32_t flags = g.blend ? uint32_t(kBlend) : 0u;
  if (!g.texturing) {
    rect(l, t, r, b, 0, flags, 0, 0);
    return;
  }
  const Texture* tex = texture_for(g.bound);
  if (!tex) return;
  flags |= kTextured;
  if (tex->format == kA8) flags |= kAlphaOnly;
  if (g.bound->format == GGL_PIXEL_FORMAT_RGBX_8888) flags |= kOpaqueTex;
  // GGL_ONE_TO_ONE: texel = pixel + (s, t)
  rect(l, t, r, b, tex->id, flags, float(-g.s - int(tex->ax)), float(-g.t - int(tex->ay)));
}

void cb_linex(void*, const GGLcoord* v0, const GGLcoord* v1, GGLcoord width) {
  const float x0 = v0[0] / 16.f, y0 = v0[1] / 16.f, x1 = v1[0] / 16.f, y1 = v1[1] / 16.f;
  float dx = x1 - x0, dy = y1 - y0;
  const float len = sqrtf(dx * dx + dy * dy);
  if (len <= 0) return;
  const float nx = -dy / len * (width / 32.f), ny = dx / len * (width / 32.f);
  const float p[8] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x0 - nx, y0 - ny, x1 - nx, y1 - ny};
  quad(p, 0, g.blend ? uint32_t(kBlend) : 0u, 0, 0, 1, 1);
}

void cb_scissor(void*, GGLint x, GGLint y, GGLsizei w, GGLsizei h) {
  g.scissor[0] = x; g.scissor[1] = y; g.scissor[2] = w; g.scissor[3] = h;
}
void set_enable(GGLenum name, bool on) {
  if (name == GGL_BLEND) g.blend = on;
  else if (name == GGL_TEXTURE_2D) g.texturing = on;
  else if (name == GGL_SCISSOR_TEST) g.scissoring = on;
}
void cb_enable(void*, GGLenum name) { set_enable(name, true); }
void cb_disable(void*, GGLenum name) { set_enable(name, false); }
void cb_color(void*, const GGLclampx* c) {
  for (int i = 0; i < 4; ++i)
    g.color[i] = std::min(255, std::max(0, (c[i] - 1) >> 8)) / 255.f;
}
void cb_bind(void*, const GGLSurface* s) { g.bound = s; }
void cb_texcoord(void*, GGLint s, GGLint t) { g.s = s; g.t = t; }
void cb_surface(void*, const GGLSurface*) {}
void cb_active(void*, GGLuint) {}
void cb_blend(void*, GGLenum, GGLenum) {}
void cb_texint(void*, GGLenum, GGLenum, GGLint) {}

[[noreturn]] void exec_worker(const char* dir, int sock, int arena, const int buffers[2]) {
  // Move everything out of the way first so dup2 cannot overwrite a source.
  const int src[4] = {sock, arena, buffers[0], buffers[1]};
  int high[4];
  for (int i = 0; i < 4; ++i) high[i] = fcntl(src[i], F_DUPFD, 32);
  for (int i = 0; i < 4; ++i)
    if (high[i] < 0 || dup2(high[i], kSockFd + i) < 0) _exit(126);
  // In particular, do not leak recovery's DRM master fd.
  for (int fd = kBufferFd + 2; fd < 1024; ++fd) close(fd);
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  const std::string base(dir), lib = base + "/lib";
  const std::string loader = lib + "/ld-musl-aarch64.so.1";
  const std::string worker = base + "/ofox-gpu-worker";
  const std::string driver = lib + "/libvulkan_freedreno.so";
  if (access(loader.c_str(), X_OK) == 0)
    execl(loader.c_str(), loader.c_str(), "--library-path", lib.c_str(), worker.c_str(),
          driver.c_str(), static_cast<char*>(nullptr));
  else
    execl(worker.c_str(), worker.c_str(), driver.c_str(), static_cast<char*>(nullptr));
  _exit(127);
}
}  // namespace

GGLContext* ofgpu_start(const char* dir, int width, int height, int pitch, bool bgra,
                        const int buffer_fds[2]) {
  shutdown_worker();
  // The ramdisk packer resets file modes, so restore the execute bits here.
  const std::string base(dir);
  chmod((base + "/ofox-gpu-worker").c_str(), 0755);
  chmod((base + "/lib/ld-musl-aarch64.so.1").c_str(), 0755);
  if (access((base + "/ofox-gpu-worker").c_str(), X_OK)) {
    printf("ofgpu: cannot run %s/ofox-gpu-worker: %s\n", dir, strerror(errno));
    return nullptr;
  }
  char zerocopy[92] = "1";
#ifdef __ANDROID__
  __system_property_get("persist.ofox.gpu.zerocopy", zerocopy);  // empty if unset
#endif
  int arena = zerocopy[0] != '0' ? dmabuf_arena() : -1;
  const bool dmabuf = arena >= 0;
  if (!dmabuf) {
    arena = static_cast<int>(syscall(__NR_memfd_create, "ofox-gpu", 1u /*CLOEXEC*/));
    if (arena < 0 || ftruncate(arena, kArenaBytes)) {
      if (arena >= 0) close(arena);
      return nullptr;
    }
  }
  void* mapped = mmap(nullptr, kArenaBytes, PROT_READ | PROT_WRITE, MAP_SHARED, arena, 0);
  int sv[2] = {-1, -1};
  if (mapped == MAP_FAILED || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) {
    if (mapped != MAP_FAILED) munmap(mapped, kArenaBytes);
    close(arena);
    return nullptr;
  }
  g.arena = static_cast<uint8_t*>(mapped);
  g.pid = fork();
  if (g.pid == 0) exec_worker(dir, sv[1], arena, buffer_fds);
  close(sv[1]);
  if (dmabuf) g.arena_dmabuf = arena;
  else close(arena);
  arena_sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
  g.sock = sv[0];
  timeval timeout{5, 0};  // first start loads the driver
  setsockopt(g.sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  g.width = width;
  g.height = height;
  g.count = 0;
  g.staging = kCmdBytes;
  Request r{};
  r.op = static_cast<uint32_t>(Op::kInit);
  r.width = width;
  r.height = height;
  r.pitch = pitch;
  r.bgra = bgra;
  r.dmabuf = dmabuf;
  if (g.pid < 0 || !transact(r)) {
    shutdown_worker();
    return nullptr;
  }
  timeout = {2, 0};
  setsockopt(g.sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

  g.gl = GGLContext{};
  g.gl.recti = cb_recti;
  g.gl.linex = cb_linex;
  g.gl.scissor = cb_scissor;
  g.gl.enable = cb_enable;
  g.gl.disable = cb_disable;
  g.gl.color4xv = cb_color;
  g.gl.bindTexture = cb_bind;
  g.gl.texCoord2i = cb_texcoord;
  g.gl.colorBuffer = cb_surface;
  g.gl.activeTexture = cb_active;
  g.gl.blendFunc = cb_blend;
  g.gl.texEnvi = cb_texint;
  g.gl.texGeni = cb_texint;
  g.gl.texParameteri = cb_texint;
  g.blend = true;
  g.texturing = g.scissoring = false;
  return &g.gl;
}

bool ofgpu_alive() { return g.sock >= 0; }

void ofgpu_stop() {
  if (g.sock >= 0) {
    Request r{};
    r.magic = kMagic;
    r.op = static_cast<uint32_t>(Op::kQuit);
    send(g.sock, &r, sizeof(r), MSG_NOSIGNAL);
  }
  shutdown_worker();
}

bool ofgpu_present(int buffer) { return g.sock >= 0 && submit(buffer, false); }

bool ofgpu_present_slide(int buffer, int offset, bool grab) {
  if (g.sock < 0) return false;
  g.slide = offset;
  g.grab = grab;
  const bool ok = submit(buffer, false);
  g.slide = 0;
  g.grab = false;
  return ok;
}

bool ofgpu_readback(void* dst, int dst_pitch) {
  if (g.sock < 0 || !submit(-1, true)) return false;
  for (int y = 0; y < g.height; ++y)
    memcpy(static_cast<uint8_t*>(dst) + static_cast<size_t>(y) * dst_pitch,
           g.arena + kCmdBytes + static_cast<size_t>(y) * g.width * 4,
           static_cast<size_t>(g.width) * 4);
  return true;
}

void ofgpu_forget(const void* pixels) {
  if (g.sock < 0) return;
  auto it = g.textures.find(pixels);
  if (it != g.textures.end()) forget(it);
}

void ofgpu_clear(unsigned char r, unsigned char gr, unsigned char b) {
  float saved[4];
  memcpy(saved, g.color, sizeof(saved));
  const bool scissoring = g.scissoring;
  g.color[0] = r / 255.f; g.color[1] = gr / 255.f; g.color[2] = b / 255.f; g.color[3] = 1;
  g.scissoring = false;
  rect(0, 0, g.width, g.height, 0, 0, 0, 0);
  g.scissoring = scissoring;
  memcpy(g.color, saved, sizeof(saved));
}

void ofgpu_round_rect(int x, int y, int w, int h, int radius, unsigned corners) {
  if (g.sock < 0 || w <= 0 || h <= 0) return;
  const int r = std::max(0, std::min({radius, w / 2, h / 2, 4095}));
  const uint32_t flags = kBlend | kRounded | (uint32_t(r) << 8) | ((corners & 15u) << 20);
  rect(x, y, x + w, y + h, 0, flags, float(x), float(y), float(w), float(h));
}

void ofgpu_blit_stream(const unsigned char* src, int sw, int sh, int src_row_bytes,
                       int dx, int dy, int dw, int dh, bool swap_rb) {
  if (g.sock < 0 || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
  if (!upload(kStreamTexture, src, sw, sh, src_row_bytes, swap_rb ? kBGRA : kRGBA)) return;
  const bool scissoring = g.scissoring;
  g.scissoring = false;  // the CPU version ignores gr_clip as well
  rect(dx, dy, dx + dw, dy + dh, kStreamTexture,
       kTextured | kOpaqueTex | (sw != dw || sh != dh ? uint32_t(kSmooth) : 0u),
       float(dx), float(dy), float(sw) / dw, float(sh) / dh);
  g.scissoring = scissoring;
}
