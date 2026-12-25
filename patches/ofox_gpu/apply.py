#!/usr/bin/env python3
"""Hook the GPU renderer into bootable/recovery. usage: apply.py <bootable/recovery>
Apply AFTER the browser patch if you use it. Writes nothing unless every anchor matches."""
import re, shutil, sys
from pathlib import Path

here = Path(__file__).resolve().parent
rec = Path(sys.argv[1]).resolve()
files = {}

def load(p):
    if p not in files:
        files[p] = (rec / p).read_text()
    return files[p]

def edit(p, anchor, new, where="after", optional=False):
    s = load(p)
    m = list(re.finditer(anchor, s, re.M))
    if not m and optional:
        return
    if len(m) != 1:
        sys.exit(f"::error::{p}: expected one match for {anchor!r}, found {len(m)}")
    a, b = m[0].span()
    if where == "replace":
        files[p] = s[:a] + new + s[b:]
        return
    cut = b if where == "after" else a
    files[p] = s[:cut] + new + s[cut:]

if "ofgpu_" in load("minuitwrp/graphics.cpp"):
    sys.exit("already applied")

G = "minuitwrp/graphics.cpp"
edit(G, r'^#include "graphics\.h"\n', '#include <time.h>\n#include "gpu/recorder.hpp"\n')
edit(G, r'^unsigned int gr_rotation = 0;\n', '''
static GGLContext* gr_cpu_context = nullptr;
static bool gr_gpu = false;
static bool gr_gpu_lost = false;
static int gr_gpu_retries = 0;
static time_t gr_gpu_retry_at = 0;   // 0: no retry pending

static time_t gr_gpu_now()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static void gr_gpu_fallback()
{
    gr_context = gr_cpu_context;
    gr_gpu = false;
    gr_gpu_lost = true;   // the GUI redraws the whole page
}

static void gr_gpu_init()
{
    char enabled[PROPERTY_VALUE_MAX];
    property_get("persist.ofox.gpu", enabled, "1");
    int fds[2], pitch = 0;
    if (!strcmp(enabled, "0") || gr_rotation != 0 || OVERSCAN_PERCENT != 0 ||
        !drm_gpu_buffers(fds, &pitch))
        return;
    // Built into the ramdisk, so it is there before any storage is mounted.
    GGLContext* gpu = ofgpu_start("/system/ofox-gpu", gr_draw->width, gr_draw->height, pitch,
                                  gr_mem_surface.format == GGL_PIXEL_FORMAT_BGRA_8888, fds);
    close(fds[0]);
    close(fds[1]);
    if (!gpu) {
        printf("ofgpu: not available, using the CPU renderer\\n");
        // the GPU node or its firmware may not be ready this early: two more tries
        if (gr_gpu_retries < 2)
            gr_gpu_retry_at = gr_gpu_now() + (gr_gpu_retries++ ? 20 : 5);
        return;
    }
    gr_cpu_context = gr_context;
    gr_context = gpu;
    gr_gpu = true;
    ofgpu_clear(0, 0, 0);
    printf("ofgpu: GPU renderer active\\n");
}

bool gr_gpu_take_lost()
{
    const bool lost = gr_gpu_lost;
    gr_gpu_lost = false;
    return lost;
}

bool gr_gpu_active()
{
    return gr_gpu;
}

void gr_gpu_round_rect(int x, int y, int w, int h, int radius, unsigned corners)
{
    ofgpu_round_rect(x, y, w, h, radius, corners);
}

void gr_gpu_forget(const void* pixels)
{
    ofgpu_forget(pixels);
}

void gr_gpu_sync()
{
    if (gr_gpu && !ofgpu_readback(gr_draw->data, gr_draw->row_bytes))
        gr_gpu_fallback();
}
''')
edit(G, r'^void gr_clear\(\)\n\{\n', '''    if (gr_gpu) {
        ofgpu_clear(gr_current_r, gr_current_g, gr_current_b);
        return;
    }
''')
edit(G, r'^void gr_flip\(\) \{\n', '''    if (!gr_gpu && gr_gpu_retry_at && gr_gpu_now() >= gr_gpu_retry_at) {
        gr_gpu_retry_at = 0;
        gr_gpu_init();
        if (gr_gpu) {
            gr_gpu_lost = true;   // redraw the whole page on the GPU
            return;
        }
    }
    if (gr_gpu) {
        if (ofgpu_present(drm_gpu_back_buffer()))
            drm_gpu_present();
        else
            gr_gpu_fallback();
        return;
    }
''')
edit(G, r'^    gr_flip\(\);\n    gr_flip\(\);\n', '    gr_gpu_init();\n')
edit(G, r'^void gr_exit\(void\)\n\{\n', '''    if (gr_gpu) {
        ofgpu_stop();
        gr_context = gr_cpu_context;
        gr_gpu = false;
    }
''')
edit(G, r'^    GGLSurface\* ms = \(GGLSurface\*\) surface;\n', '    ofgpu_forget(ms->data);\n')
edit(G, r'^    // Now, copy the data\n', '    gr_gpu_sync();\n')
edit(G, r'^void gr_write_frame_to_file\(int fd\)\n\{\n', '    gr_gpu_sync();\n')
# browser patch: its direct-to-CPU-buffer blit becomes a textured quad
edit(G, r'^void gr_blit_bgra_scaled\([^)]*\)\n\{\n', '''    if (gr_gpu) {
#if defined(RECOVERY_ARGB) || defined(RECOVERY_BGRA) || defined(RECOVERY_ABGR)
        const bool swap_rb = false;
#else
        const bool swap_rb = true;
#endif
        ofgpu_blit_stream(src, sw, sh, src_row_bytes, dx, dy, dw, dh, swap_rb);
        return;
    }
''', optional=True)

edit("minuitwrp/graphics.h", r'^minui_backend\* open_overlay\(\);\n', '''
// GPU renderer: DRM backend side
bool drm_gpu_buffers(int fds[2], int* pitch);
int drm_gpu_back_buffer();
void drm_gpu_present();
''')
edit("minuitwrp/graphics_drm.cpp", r'^static void drm_exit\(', '''bool drm_gpu_buffers(int fds[2], int* pitch) {
    if (drm_fd < 0 || !draw_buf || draw_buf->pixel_bytes != 4)
        return false;
    for (int i = 0; i < 2; ++i) {
        if (drmPrimeHandleToFD(drm_fd, drm_surfaces[i]->handle, DRM_CLOEXEC | DRM_RDWR, &fds[i])) {
            if (i) close(fds[0]);
            return false;
        }
    }
    *pitch = draw_buf->row_bytes;
    return true;
}

int drm_gpu_back_buffer() {
    return current_buffer;
}

void drm_gpu_present() {
    update_plane_fb();
    current_buffer = 1 - current_buffer;
}

''', where="before")

edit("minuitwrp/include/minuitwrp/minui.h", r'^void gr_flip\(void\);\n', '''bool gr_gpu_take_lost();
bool gr_gpu_active();
// current gr_color; corners: 1 TL, 2 TR, 4 BL, 8 BR
void gr_gpu_round_rect(int x, int y, int w, int h, int radius, unsigned corners);
void gr_gpu_forget(const void* pixels);   // call before freeing pixels that were blitted
void gr_gpu_sync();                       // make gr_draw->data current before reading it
''')
edit("minuitwrp/graphics_utils.cpp", r'^int gr_save_screenshot\(const char \*dest\)\n\{\n', '    gr_gpu_sync();\n')
edit("minuitwrp/truetype.cpp", r'^\tfree\(e->surface\.data\);\n', '\tgr_gpu_forget(e->surface.data);\n', where="before")
edit("minuitwrp/resources.cpp", r'^    if \(pSurface\) \{\n(?=        free\(pSurface\);)', '        gr_gpu_forget(pSurface->data);\n')
edit("gui/scrolllist.cpp", r'^\t\tfree\(img\);\n', '\t\tgr_gpu_forget(img);\n\t\tgr_gpu_forget(hl_img);\n', where="before")
# rounded list groups: drawn by the shader, no image built on the CPU
S = "gui/scrolllist.cpp"
edit(S, r'^\t\timg = createShape\(', '''\t\tif (gr_gpu_active()) {
\t\t\tconst unsigned round = (groupStatus == 1 || groupStatus == 4 ? 3u : 0u) |
\t\t\t\t(groupStatus >= 3 ? 12u : 0u);
\t\t\tgr_color(groupColor.red, groupColor.green, groupColor.blue, groupColor.alpha);
\t\t\tgr_gpu_round_rect(x, y, w, h, r, round);
\t\t\tif (isHighlight) {
\t\t\t\tgr_color(highlightColor.red, highlightColor.green, highlightColor.blue, highlightColor.alpha);
\t\t\t\tgr_gpu_round_rect(x, y, w, h, r, round);
\t\t\t}
\t\t} else {
''', where="before")
edit(S, r'^\t\tres_free_surface\(surface\);\n', '\t\t}\n', where="before")

# text: the GPU draws cached glyphs, so no image is composed per string
T = "minuitwrp/truetype.cpp"
edit(T, r'^\s*data = \(uint8_t \*\)malloc\(total_w\*height\);\n\s*memset\(data, 0, total_w\*height\);',
     '\tdata = gr_gpu_active() ? nullptr : (uint8_t *)calloc(total_w, height);\n', where="replace")
edit(T, r'^\t\t\tgr_ttf_copy_glyph_to_surface\(surface, ',
     '\t\t\tif (data) gr_ttf_copy_glyph_to_surface(surface, ', where="replace")
edit(T, r'^\tFT_Done_Glyph\(\(FT_Glyph\)e->glyph\);\n', '\tgr_gpu_forget(e->glyph->bitmap.buffer);\n', where="before")
edit(T, r'^\tGGLSurface string_surface_rotated;\n', '''\t// composed lazily if the GPU was lost after this string was cached
\tif (!e->surface.data && !gr_gpu_active())
\t\tgr_ttf_render_text(font, &e->surface, e->key->text, e->key->max_width);

''', where="before")
edit(T, r'^\t// Figuring out display coordinates works', '''\tif (gr_gpu_active()) {
\t\tconst char *itr = e->key->text.c_str();
\t\tconst int right = x + e->surface.width;
\t\tint pen = 0, prev = 0;
\t\tgl->enable(gl, GGL_TEXTURE_2D);
\t\twhile (*itr) {
\t\t\tunsigned int unicode = 0;
\t\t\titr += utf8_to_unicode(itr, &unicode);
\t\t\tconst int idx = FT_Get_Char_Index(font->face, unicode);
\t\t\tTrueTypeCacheEntry *ent = gr_ttf_glyph_cache_get(font, idx);
\t\t\tif (ent) {
\t\t\t\tint kern = 0;
\t\t\t\tif (FT_HAS_KERNING(font->face) && prev && idx) {
\t\t\t\t\tFT_Vector delta;
\t\t\t\t\tFT_Get_Kerning(font->face, prev, idx, FT_KERNING_DEFAULT, &delta);
\t\t\t\t\tkern = delta.x >> 6;
\t\t\t\t}
\t\t\t\tconst int advance = ent->glyph->root.advance.x >> 16;
\t\t\t\tif (max_width != -1 && pen + kern + advance > max_width)
\t\t\t\t\tbreak;
\t\t\t\tpen += kern;
\t\t\t\tconst FT_Bitmap &bm = ent->glyph->bitmap;
\t\t\t\tif (bm.pixel_mode == FT_PIXEL_MODE_GRAY && bm.pitch > 0) {
\t\t\t\t\tGGLSurface gs = {};
\t\t\t\t\tgs.version = sizeof(gs);
\t\t\t\t\tgs.width = bm.width;
\t\t\t\t\tgs.height = bm.rows;
\t\t\t\t\tgs.stride = bm.pitch;
\t\t\t\t\tgs.data = (GGLubyte*)bm.buffer;
\t\t\t\t\tgs.format = GGL_PIXEL_FORMAT_A_8;
\t\t\t\t\tconst int gx = x + pen + ent->glyph->left;
\t\t\t\t\tconst int gy = y + font->base - ent->glyph->top;
\t\t\t\t\tconst int l = std::max(gx, x), t = std::max(gy, y);
\t\t\t\t\tconst int r = std::min(gx + (int)bm.width, right);
\t\t\t\t\tconst int b = std::min(gy + (int)bm.rows, y_bottom);
\t\t\t\t\tif (l < r && t < b) {
\t\t\t\t\t\tgl->bindTexture(gl, &gs);
\t\t\t\t\t\tgl->texCoord2i(gl, -gx, -gy);
\t\t\t\t\t\tgl->recti(gl, l, t, r, b);
\t\t\t\t\t}
\t\t\t\t}
\t\t\t\tpen += advance;
\t\t\t}
\t\t\tprev = idx;
\t\t}
\t\tgl->disable(gl, GGL_TEXTURE_2D);
\t\tpthread_mutex_unlock(&font->mutex);
\t\treturn res;
\t}

''', where="before")

edit("minuitwrp/Android.bp", r'^\s*"events\.cpp"', ',\n        "gpu/recorder.cpp"')
edit("gui/gui.cpp", r'^\t\tblankTimer\.checkForTimeout\(\);\n(?=\t\tif \(stop_on_page_done)', '\t\tif (gr_gpu_take_lost())\n\t\t\tgui_forceRender();\n', where="before")

for p, s in files.items():
    (rec / p).write_text(s)
shutil.copytree(here / "src/minuitwrp/gpu", rec / "minuitwrp/gpu", dirs_exist_ok=True)
print(f"ofgpu: patched {len(files)} files")
