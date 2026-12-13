#pragma once

#include <stdbool.h>
#include <stdint.h>

// A pixel location (origin top-left, x right, y down).
typedef struct {
    int x;
    int y;
} img_point_t;

// An axis-aligned rectangle; (x, y) is the top-left corner.
typedef struct {
    int x;
    int y;
    int width;
    int height;
} img_rect_t;

// --- Color conversion ----------------------------------------------------

// RGB888 -> 8-bit grayscale, ITU-R BT.601 luma. dst needs width*height bytes.
void image_rgb888_to_gray8(const uint8_t *src, int width, int height, uint8_t *dst);

// --- Affine resampling ---------------------------------------------------
//
// Rotation resamples through one affine map, bilinear (like
// AI-on-the-edge-device's AntiAliasing rotation), never nearest-neighbor.
// Coordinates are pixel indices.

// dst -> src: src_x = a*x + b*y + c, src_y = d*x + e*y + f.
typedef struct {
    float a, b, c;
    float d, e, f;
} img_affine_t;

// The "view" is the camera frame flipped left-right (if mirror), then
// rotated clockwise by rotation_deg about its center, the same order as
// the web UI's canvas; all setup coordinates
// (ROIs, reference points) live in it. Width and height swap when the
// rotation is closer to 90/270 than to 0/180. Returns the view -> frame map.
img_affine_t image_view_to_frame(int frame_width, int frame_height, float rotation_deg, bool mirror,
                                 int *out_view_width, int *out_view_height);

// Fills dst (width x height, `channels` bytes/px) so that dst pixel (i, j)
// is the bilinear sample of src at map(x0 + i, y0 + j). Samples outside
// src get `fill`; returns how many did (0 = the rect lies fully inside).
int image_warp_bilinear(const uint8_t *src, int src_width, int src_height, int channels,
                        const img_affine_t *map, int x0, int y0, int width, int height,
                        uint8_t fill, uint8_t *dst);

// Fills one row of the warp output (row `row` of the width x height rect
// at x0,y0) exactly as image_warp_bilinear would. dst_row needs
// width * channels bytes.
void image_warp_row(const uint8_t *src, int src_width, int src_height, int channels,
                    const img_affine_t *map, int x0, int y0, int width, int row,
                    uint8_t fill, uint8_t *dst_row);

// Warps the rect and resizes it to dst_width x dst_height in one pass,
// without materializing the native-size crop: identical output to
// image_warp_bilinear followed by image_resize. Peak extra memory is one
// native row. *outside (if non-NULL) is set when any rect pixel center
// maps outside the source (the same condition image_warp_bilinear counts;
// affine extrema over a rect occur at its corners). False only on
// allocation failure.
bool image_warp_resize(const uint8_t *src, int src_width, int src_height, int channels,
                       const img_affine_t *map, int x0, int y0, int width, int height,
                       uint8_t fill, uint8_t *dst, int dst_width, int dst_height, bool *outside);

// --- Resize --------------------------------------------------------------

// Scales src to dst_width x dst_height with the vendored stb_image_resize2
// (stbir_resize_uint8_linear): Mitchell when shrinking, Catmull-Rom when
// enlarging, an unchanged axis copied, linear color, clamped edges. The
// models/ are trained against that filter pair, so ROI crops
// must go through it. False on allocation failure.
bool image_resize(const uint8_t *src, int src_width, int src_height,
                  uint8_t *dst, int dst_width, int dst_height, int channels);
