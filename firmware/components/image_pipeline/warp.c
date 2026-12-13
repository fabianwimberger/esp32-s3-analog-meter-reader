#include "image_pipeline.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979f

img_affine_t image_view_to_frame(int frame_width, int frame_height, float rotation_deg, bool mirror,
                                 int *out_view_width, int *out_view_height)
{
    float rad = rotation_deg * PI_F / 180.0f;
    float c = cosf(rad);
    float s = sinf(rad);
    // Snap float noise at multiples of 90 degrees so those rotations are
    // exact pixel permutations.
    if (fabsf(c) < 1e-6f) c = 0.0f;
    if (fabsf(s) < 1e-6f) s = 0.0f;

    bool swap = fabsf(s) > fabsf(c);
    int view_width = swap ? frame_height : frame_width;
    int view_height = swap ? frame_width : frame_height;
    *out_view_width = view_width;
    *out_view_height = view_height;

    // Pixel-index centers ((n - 1) / 2): a 90 degree turn then maps every
    // pixel onto a pixel. A view offset v from its center is the frame
    // offset rotated clockwise, so frame = center + R(-rad) * v.
    float view_cx = (view_width - 1) / 2.0f;
    float view_cy = (view_height - 1) / 2.0f;
    float frame_cx = (frame_width - 1) / 2.0f;
    float frame_cy = (frame_height - 1) / 2.0f;

    // Mirror flips the view x before the rotation, i.e. u = -(x - view_cx):
    // it negates the x row of the map and re-centers with +c*view_cx.
    float a = mirror ? -c : c;
    float d = mirror ? s : -s;
    float cc = mirror ? frame_cx + c * view_cx - s * view_cy : frame_cx - (c * view_cx + s * view_cy);
    float ff = mirror ? frame_cy - s * view_cx - c * view_cy : frame_cy - (-s * view_cx + c * view_cy);
    return (img_affine_t){ .a = a, .b = s, .c = cc, .d = d, .e = c, .f = ff };
}

// Samples one output pixel; returns false (and writes `fill`) when the
// mapped source point lies outside the frame.
static bool warp_pixel(const uint8_t *src, int src_width, int src_height, int channels,
                       const img_affine_t *map, float x, float y, uint8_t fill, uint8_t *out)
{
    float max_x = (float)(src_width - 1);
    float max_y = (float)(src_height - 1);
    float sx = map->a * x + map->b * y + map->c;
    float sy = map->d * x + map->e * y + map->f;
    if (!(sx >= 0.0f && sy >= 0.0f && sx <= max_x && sy <= max_y)) {
        memset(out, fill, (size_t)channels);
        return false;
    }

    int ix = (int)sx; // sx >= 0, so truncation is floor
    int iy = (int)sy;
    float fx = sx - (float)ix;
    float fy = sy - (float)iy;
    // On the last row/column the far neighbor has zero weight.
    int ix2 = ix + 1 < src_width ? ix + 1 : ix;
    int iy2 = iy + 1 < src_height ? iy + 1 : iy;
    const uint8_t *p00 = src + ((size_t)iy * (size_t)src_width + (size_t)ix) * (size_t)channels;
    const uint8_t *p10 = src + ((size_t)iy * (size_t)src_width + (size_t)ix2) * (size_t)channels;
    const uint8_t *p01 = src + ((size_t)iy2 * (size_t)src_width + (size_t)ix) * (size_t)channels;
    const uint8_t *p11 = src + ((size_t)iy2 * (size_t)src_width + (size_t)ix2) * (size_t)channels;
    float w00 = (1.0f - fx) * (1.0f - fy);
    float w10 = fx * (1.0f - fy);
    float w01 = (1.0f - fx) * fy;
    float w11 = fx * fy;
    for (int ch = 0; ch < channels; ch++) {
        float v = w00 * p00[ch] + w10 * p10[ch] + w01 * p01[ch] + w11 * p11[ch];
        out[ch] = (uint8_t)(v + 0.5f);
    }
    return true;
}

int image_warp_bilinear(const uint8_t *src, int src_width, int src_height, int channels,
                        const img_affine_t *map, int x0, int y0, int width, int height,
                        uint8_t fill, uint8_t *dst)
{
    int outside = 0;
    for (int j = 0; j < height; j++) {
        for (int i = 0; i < width; i++) {
            uint8_t *out = dst + ((size_t)j * (size_t)width + (size_t)i) * (size_t)channels;
            if (!warp_pixel(src, src_width, src_height, channels, map, (float)(x0 + i), (float)(y0 + j), fill, out)) {
                outside++;
            }
        }
    }
    return outside;
}

void image_warp_row(const uint8_t *src, int src_width, int src_height, int channels,
                    const img_affine_t *map, int x0, int y0, int width, int row,
                    uint8_t fill, uint8_t *dst_row)
{
    float y = (float)(y0 + row);
    for (int i = 0; i < width; i++) {
        warp_pixel(src, src_width, src_height, channels, map, (float)(x0 + i), y, fill,
                   dst_row + (size_t)i * (size_t)channels);
    }
}
