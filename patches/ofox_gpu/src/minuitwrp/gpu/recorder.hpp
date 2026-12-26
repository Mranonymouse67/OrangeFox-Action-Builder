// Drop-in GGLContext that records drawing for the GPU worker.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <pixelflinger/pixelflinger.h>

// Starts the worker. Returns the recording context, or nullptr (keep using pixelflinger).
GGLContext* ofgpu_start(const char* dir, int width, int height, int pitch, bool bgra,
                        const int buffer_fds[2]);
void ofgpu_stop();
// Draws everything recorded and copies the frame into scanout buffer `buffer`.
bool ofgpu_present(int buffer);
// One frame of a page slide: |offset| columns of the new canvas next to the old
// page. grab: first copy the old page from the buffer that is on screen.
bool ofgpu_present_slide(int buffer, int offset, bool grab);
// Copies the current canvas into `dst` (screenshots, gr_get_surface).
bool ofgpu_readback(void* dst, int dst_pitch);
// Call before pixel memory that may have been drawn is freed or rewritten.
void ofgpu_forget(const void* pixels);
void ofgpu_clear(unsigned char r, unsigned char g, unsigned char b);
// Scaled opaque image that changes every call (browser frames). swap_rb: the source
// bytes are B,G,R,A and the draw buffer is R,G,B,A.
void ofgpu_blit_stream(const unsigned char* src, int sw, int sh, int src_row_bytes,
                       int dx, int dy, int dw, int dh, bool swap_rb);
bool ofgpu_alive();
// Antialiased rounded rectangle in the current colour. corners: 1 TL, 2 TR, 4 BL, 8 BR.
void ofgpu_round_rect(int x, int y, int w, int h, int radius, unsigned corners);
