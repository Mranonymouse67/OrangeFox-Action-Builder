#!/usr/bin/env python3
"""Verbose GPU renderer logging to recovery.log. usage: apply.py <bootable/recovery>
Needs the GPU renderer patch first. Not for use together with patches/overlap.

  ofgpu-info:    GPU and governor settings at start
  ofgpu-page:    page changes
  ofgpu-stats:   one line per batch sent to the GPU (what was in it, round-trip time)
  ofgpu-worker:  the same batch inside the worker (see worker.cpp)
  ofgpu-present: time waiting for the last flip, drawing, and committing the next"""
import sys
from pathlib import Path

rec = Path(sys.argv[1]).resolve()
files = {}

def edit(rel, old, new, optional=False):
    if rel not in files:
        b = (rec / rel).read_bytes()
        files[rel] = [b.decode("utf-8", "surrogateescape").replace("\r\n", "\n"), b"\r\n" in b]
    s = files[rel][0]
    if s.count(old) != 1:
        if optional:
            print(f"::warning::gpustats: skipped, {s.count(old)} x {old!r} in {rel}")
            return
        sys.exit(f"::error::{rel}: expected one {old!r}, found {s.count(old)}")
    files[rel][0] = s.replace(old, new)

R = "minuitwrp/gpu/recorder.cpp"
edit(R, "#include <math.h>\n", "#include <math.h>\n#include <time.h>\n")

edit(R, "bool submit(int present, bool readback) {\n", r'''double log_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}

// First line of a sysfs file, or "?".
std::string sys_line(const char* path) {
  char buf[256] = "?";
  if (FILE* f = fopen(path, "r")) {
    if (fgets(buf, sizeof(buf), f)) buf[strcspn(buf, "\n")] = 0;
    fclose(f);
  }
  return buf;
}

bool submit(int present, bool readback) {
''')

edit(R, """  g.count = 0;
  g.staging = kCmdBytes;
  return transact(r);
}
""", r'''  static uint32_t batch = 0;
  r.log = ++batch;
  unsigned draws = 0, blended = 0, textured = 0, uploads = 0, stream = 0, glyphs = 0, frees = 0;
  size_t bytes = 0;
  double covered = 0;  // pixels, counting overdraw
  const Command* list = reinterpret_cast<const Command*>(g.arena);
  for (uint32_t i = 0; i < g.count; ++i) {
    const Command& c = list[i];
    if (c.cmd == Cmd::kDraw) {
      ++draws;
      if (c.draw.flags & kBlend) ++blended;
      if (c.draw.flags & kTextured) ++textured;
      covered += double(c.draw.clip[2] - c.draw.clip[0]) * (c.draw.clip[3] - c.draw.clip[1]);
    } else if (c.cmd == Cmd::kFree) {
      ++frees;
    } else {
      ++uploads;
      if (c.texture == kStreamTexture) ++stream;
      if (c.texture == kAtlasTexture) ++glyphs;
      bytes += static_cast<size_t>(c.upload.width) * c.upload.height * (c.upload.format == kA8 ? 1 : 4);
    }
  }
  const uint32_t commands = g.count;
  g.count = 0;
  g.staging = kCmdBytes;
  const double from = log_ms();
  const bool ok = transact(r);
  const double to = log_ms();
  printf("ofgpu-stats: #%u t=%.1f total %.2f ms, present %d, readback %d, slide %d, commands %u, "
         "draws %u (blend %u, textured %u), covered %.2f screens, uploads %u (%zu KB, glyph %u, "
         "stream %u), frees %u, cache %zu entries %zu KB, clock %s Hz, busy %s, ok %d\n",
         batch, from, to - from, present, int(readback), r.slide, commands, draws, blended, textured,
         covered / (double(g.width) * g.height), uploads, bytes / 1024, glyphs, stream, frees,
         g.textures.size(), g.cached / 1024, sys_line("/sys/class/kgsl/kgsl-3d0/gpuclk").c_str(),
         sys_line("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage").c_str(), int(ok));
  return ok;
}
''')

edit(R, "  Request r{};\n  r.op = static_cast<uint32_t>(Op::kInit);\n", r'''  printf("ofgpu-info: screen %dx%d, pitch %d, bgra %d, dmabuf %d\n",
         width, height, pitch, int(bgra), int(dmabuf));
  for (const char* n : {"gpu_model", "devfreq/governor", "devfreq/available_governors",
                        "devfreq/min_freq", "devfreq/max_freq", "devfreq/available_frequencies",
                        "min_pwrlevel", "max_pwrlevel", "throttling"}) {
    const std::string path = std::string("/sys/class/kgsl/kgsl-3d0/") + n;
    printf("ofgpu-info: %s: %s\n", n, sys_line(path.c_str()).c_str());
  }
  Request r{};
  r.op = static_cast<uint32_t>(Op::kInit);
''')

G = "minuitwrp/graphics.cpp"
edit(G, """        if (ofgpu_present(drm_gpu_back_buffer()))
            drm_gpu_present();
        else
            gr_gpu_fallback();
        return;
""", r'''        static double last = 0;
        const auto ms = [] {
            struct timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
        };
        const double start = ms();
        const int back = drm_gpu_back_buffer();   // with smooth_ui: waits for the last flip
        const double waited = ms();
        const bool ok = ofgpu_present(back);
        const double drawn = ms();
        if (ok)
            drm_gpu_present();
        else
            gr_gpu_fallback();
        const double end = ms();
        printf("ofgpu-present: t=%.1f since last %.1f ms, flip wait %.2f ms, gpu %.2f ms, commit %.2f ms\n",
               start, last ? start - last : 0.0, waited - start, drawn - waited, end - drawn);
        last = start;
        return;
''')

edit("gui/pages.cpp", "int PageManager::ChangePage(std::string name)\n{\n",
     'int PageManager::ChangePage(std::string name)\n{\n\tprintf("ofgpu-page: %s\\n", name.c_str());\n',
     optional=True)

for rel, (s, crlf) in files.items():
    (rec / rel).write_bytes((s.replace("\n", "\r\n") if crlf else s).encode("utf-8", "surrogateescape"))
print(f"gpustats: patched {len(files)} files")
