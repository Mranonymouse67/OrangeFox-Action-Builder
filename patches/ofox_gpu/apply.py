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
    cut = b if where == "after" else a
    files[p] = s[:cut] + new + s[cut:]

if "ofgpu_" in load("minuitwrp/graphics.cpp"):
    sys.exit("already applied")

G = "minuitwrp/graphics.cpp"
edit(G, r'^#include "graphics\.h"\n', '#include "gpu/recorder.hpp"\n')
edit(G, r'^unsigned int gr_rotation = 0;\n', '''
static GGLContext* gr_cpu_context = nullptr;
static bool gr_gpu = false;
static bool gr_gpu_lost = false;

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
    GGLContext* gpu = ofgpu_start("/system/ofox-gpu", gr_draw->width, gr_draw->height, pitch,
                                  gr_mem_surface.format == GGL_PIXEL_FORMAT_BGRA_8888, fds);
    close(fds[0]);
    close(fds[1]);
    if (!gpu) {
        printf("ofgpu: not available, using the CPU renderer\\n");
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
edit(G, r'^void gr_flip\(\) \{\n', '''    if (gr_gpu) {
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
void gr_gpu_forget(const void* pixels);   // call before freeing pixels that were blitted
void gr_gpu_sync();                       // make gr_draw->data current before reading it
''')
edit("minuitwrp/graphics_utils.cpp", r'^int gr_save_screenshot\(const char \*dest\)\n\{\n', '    gr_gpu_sync();\n')
edit("minuitwrp/truetype.cpp", r'^\tfree\(e->surface\.data\);\n', '\tgr_gpu_forget(e->surface.data);\n', where="before")
edit("minuitwrp/resources.cpp", r'^    if \(pSurface\) \{\n(?=        free\(pSurface\);)', '        gr_gpu_forget(pSurface->data);\n')
edit("gui/scrolllist.cpp", r'^\t\tfree\(img\);\n', '\t\tgr_gpu_forget(img);\n\t\tgr_gpu_forget(hl_img);\n', where="before")
edit("minuitwrp/Android.bp", r'^\s*"events\.cpp"', ',\n        "gpu/recorder.cpp"')
edit("gui/gui.cpp", r'^\t\tblankTimer\.checkForTimeout\(\);\n(?=\t\tif \(stop_on_page_done)', '\t\tif (gr_gpu_take_lost())\n\t\t\tgui_forceRender();\n', where="before")

for p, s in files.items():
    (rec / p).write_text(s)
shutil.copytree(here / "src/minuitwrp/gpu", rec / "minuitwrp/gpu", dirs_exist_ok=True)
print(f"ofgpu: patched {len(files)} files")
