// Recovery <-> GPU worker. fds in the worker: 3 socket, 4 arena, 5/6 scanout dma-bufs.
// Recovery writes commands and texels into the arena, sends one Request, sleeps until Reply.
#pragma once
#include <cstdint>

namespace ofgpu {
constexpr uint32_t kMagic = 0x4f46474cU;            // OFGL
constexpr size_t kArenaBytes = 48u << 20;
constexpr size_t kCmdBytes = 1u << 20;              // commands first, texel staging after
constexpr int kSockFd = 3, kArenaFd = 4, kBufferFd = 5;

enum class Op : uint32_t { kInit = 1, kSubmit, kQuit };
struct Request {
  uint32_t magic, op;
  uint32_t width, height, pitch, bgra;              // kInit (bgra: canvas byte order)
  uint32_t commands;                                // kSubmit
  int32_t present;                                  // buffer index, or -1
  uint32_t readback;                                // canvas -> arena at kCmdBytes
  uint32_t dmabuf;                                  // kInit: the arena is a dma-buf
  int32_t slide;                                    // page transition: columns of the new page, <0 from the left
  uint32_t grab;                                    // keep the on-screen frame as the old page
  uint32_t log;                                     // kSubmit: batch number to log, 0 = quiet
};
struct Reply { uint32_t magic, ok; };

enum class Cmd : uint32_t { kDraw = 1, kUpload, kFree };
enum TexFormat : uint32_t { kRGBA = 0, kBGRA = 1, kA8 = 2 };
enum DrawFlags : uint32_t { kTextured = 1, kAlphaOnly = 2, kOpaqueTex = 4, kBlend = 8, kRounded = 16,
                            kSmooth = 32 };  // kSmooth: scaled texture, filtered
// kRounded: origin = rect top-left, scale = rect size, flags bits 8..19 radius, 20..23 corners

struct Command {
  Cmd cmd;
  uint32_t texture;                                 // 0 = solid
  union {
    struct {
      float p[8];                                   // quad corners, triangle-strip order
      float color[4];
      float origin[2], scale[2];                    // texel = (pixel - origin) * scale
      int32_t clip[4];                              // x0 y0 x1 y1
      uint32_t flags;
    } draw;
    struct { uint32_t width, height, format, offset,  // tightly packed rows
                      x, y, full_w, full_h; } upload;               // part of a full_w x full_h texture (0: all of it)
  };
};
}  // namespace ofgpu
