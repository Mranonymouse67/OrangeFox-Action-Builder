
// Telegram: JPEG from an open file, scaled to exactly w x h.
// mode 0 fills and crops, 1 also cuts a circle, 2 fits inside on black.
// Pictures come from other people, so a bad file must fail instead of ending
// recovery, which is what libjpeg's default error handler does.
// Always built: apply.py links libjpeg, so device trees need no TW_INCLUDE_JPEG.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <jpeglib.h>

struct fox_jpeg_error {
    struct jpeg_error_mgr base;
    jmp_buf jump;
};

static void fox_jpeg_fail(j_common_ptr info) {
    longjmp(reinterpret_cast<fox_jpeg_error*>(info->err)->jump, 1);
}

static void fox_jpeg_quiet(j_common_ptr, int) {}

int res_load_photo_fd(int fd, int w, int h, int mode, gr_surface* out) {
    *out = NULL;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return -1;
    FILE* fp = fdopen(dup(fd), "rb");
    if (!fp) return -1;

    struct jpeg_decompress_struct info;
    struct fox_jpeg_error error;
    unsigned char* volatile rgb = NULL;
    info.err = jpeg_std_error(&error.base);
    error.base.error_exit = fox_jpeg_fail;
    error.base.emit_message = fox_jpeg_quiet;
    if (setjmp(error.jump)) {
        jpeg_destroy_decompress(&info);
        free(rgb);
        fclose(fp);
        return -1;
    }
    jpeg_create_decompress(&info);
    jpeg_stdio_src(&info, fp);
    jpeg_read_header(&info, TRUE);
    if (!info.image_width || !info.image_height ||
        info.image_width > 8192 || info.image_height > 8192)
        longjmp(error.jump, 1);
    info.out_color_space = JCS_RGB;
    info.scale_num = 1;
    info.scale_denom = 1;
    while (info.scale_denom < 8 &&
           info.image_width / (info.scale_denom * 2) >= (unsigned) w &&
           info.image_height / (info.scale_denom * 2) >= (unsigned) h)
        info.scale_denom *= 2;
    jpeg_start_decompress(&info);
    const int sw = info.output_width, sh = info.output_height;
    if (info.output_components != 3 || (long long) sw * sh > 16LL * 1024 * 1024)
        longjmp(error.jump, 1);
    rgb = static_cast<unsigned char*>(malloc((size_t) sw * sh * 3));
    if (!rgb) longjmp(error.jump, 1);
    while (info.output_scanline < info.output_height) {
        unsigned char* row = rgb + (size_t) info.output_scanline * sw * 3;
        jpeg_read_scanlines(&info, &row, 1);
    }
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    fclose(fp);

    GGLSurface* surface = static_cast<GGLSurface*>(malloc(sizeof(GGLSurface) + (size_t) w * h * 4));
    if (!surface) {
        free(rgb);
        return -1;
    }
    unsigned char* pixels = reinterpret_cast<unsigned char*>(surface + 1);
    surface->version = sizeof(GGLSurface);
    surface->width = w;
    surface->height = h;
    surface->stride = w;
    surface->data = pixels;
    surface->format = GGL_PIXEL_FORMAT_RGBX_8888;
    if (mode == 1) {
#if defined(RECOVERY_BGRA)
        surface->format = GGL_PIXEL_FORMAT_BGRA_8888;
#else
        surface->format = GGL_PIXEL_FORMAT_RGBA_8888;
#endif
    }
#if defined(RECOVERY_ARGB) || defined(RECOVERY_BGRA) || defined(RECOVERY_ABGR)
    const int red = 2, blue = 0;
#else
    const int red = 0, blue = 2;
#endif
    // Source pixels per destination pixel, 16.16 fixed point.
    const long long step_x = ((long long) sw << 16) / w, step_y = ((long long) sh << 16) / h;
    long long step = mode == 2 ? (step_x > step_y ? step_x : step_y)
                               : (step_x < step_y ? step_x : step_y);
    if (step < 1) step = 1;
    const long long left = (((long long) sw << 16) - step * w) / 2;
    const long long top = (((long long) sh << 16) - step * h) / 2;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            unsigned char* p = pixels + ((size_t) y * w + x) * 4;
            const long long fx = left + step * x, fy = top + step * y;
            const long long sx = fx < 0 ? -1 : fx >> 16, sy = fy < 0 ? -1 : fy >> 16;
            const unsigned char* in = (sx >= 0 && sx < sw && sy >= 0 && sy < sh)
                                      ? rgb + ((size_t) sy * sw + sx) * 3 : NULL;
            p[red] = in ? in[0] : 0;
            p[1] = in ? in[1] : 0;
            p[blue] = in ? in[2] : 0;
            const long long cx = 2 * x + 1 - w, cy = 2 * y + 1 - h;
            p[3] = (mode != 1 || cx * cx + cy * cy <= (long long) w * w) ? 255 : 0;
        }
    }
    free(rgb);
    *out = (gr_surface) surface;
    return 0;
}
