// Software canvas with FreeType text.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <ft2build.h>
#include FT_FREETYPE_H
#include "minuitwrp/minui.h"
#include "minuitwrp/truetype.hpp"

int W = 1080, H = 2340;
std::vector<uint8_t> canvas;
static int cr, cg, cb, ca, clx, cly, clw = 1 << 20, clh = 1 << 20;
static FT_Library ft;
struct Font { FT_Face face; int size; };
struct Surface { int w, h; std::vector<uint32_t> p; };

void* load_font(const char* path, int size) {
    if (!ft) FT_Init_FreeType(&ft);
    Font* f = new Font{nullptr, size};
    if (FT_New_Face(ft, path, 0, &f->face)) exit(2);
    FT_Set_Pixel_Sizes(f->face, 0, size);
    return f;
}
static void put(int x, int y, int r, int g, int b, int a) {
    if (x < 0 || y < 0 || x >= W || y >= H || x < clx || y < cly || x >= clx + clw || y >= cly + clh) return;
    uint8_t* p = &canvas[(y * W + x) * 3];
    p[0] = (r * a + p[0] * (255 - a)) / 255;
    p[1] = (g * a + p[1] * (255 - a)) / 255;
    p[2] = (b * a + p[2] * (255 - a)) / 255;
}
void gr_color(unsigned char r, unsigned char g, unsigned char b, unsigned char a) { cr = r; cg = g; cb = b; ca = a; }
void gr_clip(int x, int y, int w, int h) { clx = x; cly = y; clw = w; clh = h; }
void gr_noclip() { clx = cly = 0; clw = clh = 1 << 20; }
void gr_fill(int x, int y, int w, int h) {
    for (int j = y; j < y + h; ++j) for (int i = x; i < x + w; ++i) put(i, j, cr, cg, cb, ca);
}
void gr_line(int x0, int y0, int x1, int y1, int width) {
    const int n = std::max({abs(x1 - x0), abs(y1 - y0), 1});
    for (int k = 0; k <= n; ++k) {
        const int x = x0 + (x1 - x0) * k / n, y = y0 + (y1 - y0) * k / n;
        for (int j = 0; j < width; ++j) for (int i = 0; i < width; ++i)
            put(x + i - width / 2, y + j - width / 2, cr, cg, cb, ca);
    }
}
gr_surface gr_render_circle(int r, unsigned char cr_, unsigned char g, unsigned char b, unsigned char) {
    Surface* s = new Surface{2 * r + 1, 2 * r + 1, std::vector<uint32_t>((2 * r + 1) * (2 * r + 1))};
    for (int y = -r; y <= r; ++y) for (int x = -r; x <= r; ++x)
        if (x * x + y * y <= r * r + r * 4 / 5)
            s->p[(y + r) * s->w + x + r] = 0xff000000u | (cr_ << 16) | (g << 8) | b;
    return s;
}
void gr_blit(gr_surface src, int sx, int sy, int w, int h, int dx, int dy) {
    Surface* s = static_cast<Surface*>(src);
    for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) {
        if (sx + i >= s->w || sy + j >= s->h) continue;
        const uint32_t p = s->p[(sy + j) * s->w + sx + i];
        put(dx + i, dy + j, (p >> 16) & 255, (p >> 8) & 255, p & 255, p >> 24);
    }
}
void res_free_surface(gr_surface s) { delete static_cast<Surface*>(s); }
int res_load_photo_fd(int, int, int, int, gr_surface*) { return -1; }

static unsigned next(const unsigned char*& s) {
    unsigned c = *s++;
    int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (extra) c &= 0x3f >> extra;
    while (extra-- && *s) c = (c << 6) | (*s++ & 0x3f);
    return c;
}
int twrpTruetype::gr_ttf_measureEx(const char* s, void* font) {
    Font* f = static_cast<Font*>(font);
    int w = 0;
    for (auto p = reinterpret_cast<const unsigned char*>(s); *p;)
        if (!FT_Load_Char(f->face, next(p), FT_LOAD_DEFAULT)) w += f->face->glyph->advance.x >> 6;
    return w;
}
int twrpTruetype::gr_ttf_getMaxFontHeight(void* font) { return static_cast<Font*>(font)->size * 5 / 4 + 2; }
int gr_textEx_scaleW(int x, int y, const char* s, void* font, int max_width, int, int) {
    Font* f = static_cast<Font*>(font);
    int pen = x;
    for (auto p = reinterpret_cast<const unsigned char*>(s); *p;) {
        if (FT_Load_Char(f->face, next(p), FT_LOAD_RENDER)) continue;
        FT_GlyphSlot g = f->face->glyph;
        if (pen - x + (g->advance.x >> 6) > max_width) break;
        for (unsigned j = 0; j < g->bitmap.rows; ++j) for (unsigned i = 0; i < g->bitmap.width; ++i)
            put(pen + g->bitmap_left + i, y + f->size - g->bitmap_top + j, cr, cg, cb,
                g->bitmap.buffer[j * g->bitmap.pitch + i]);
        pen += g->advance.x >> 6;
    }
    return pen - x;
}
int gr_fb_height() { return 100000; }
