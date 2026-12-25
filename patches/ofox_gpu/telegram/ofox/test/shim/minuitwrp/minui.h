// PC stand-in for the parts of minui the Telegram screens use.
#pragma once
typedef void* gr_surface;
#define TOP_LEFT 0
void gr_color(unsigned char r, unsigned char g, unsigned char b, unsigned char a);
void gr_clip(int x, int y, int w, int h);
int gr_fb_height();
void gr_noclip();
void gr_fill(int x, int y, int w, int h);
void gr_line(int x0, int y0, int x1, int y1, int width);
gr_surface gr_render_circle(int radius, unsigned char r, unsigned char g, unsigned char b, unsigned char a);
int gr_textEx_scaleW(int x, int y, const char *s, void* font, int max_width, int placement, int scale);
void gr_blit(gr_surface source, int sx, int sy, int w, int h, int dx, int dy);
void res_free_surface(gr_surface surface);
int res_load_photo_fd(int fd, int w, int h, int mode, gr_surface* out);
