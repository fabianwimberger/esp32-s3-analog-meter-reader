#include "image_pipeline.h"

void image_rgb888_to_gray8(const uint8_t *src, int width, int height, uint8_t *dst)
{
    int pixel_count = width * height;
    for (int i = 0; i < pixel_count; i++) {
        int r = src[i * 3 + 0];
        int g = src[i * 3 + 1];
        int b = src[i * 3 + 2];
        // BT.601 luma, fixed-point (x256) to avoid float per pixel.
        dst[i] = (uint8_t)((77 * r + 150 * g + 29 * b) >> 8);
    }
}
