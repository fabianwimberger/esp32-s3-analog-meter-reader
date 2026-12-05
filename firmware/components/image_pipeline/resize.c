#include "image_pipeline.h"

// Vendored stb_image_resize2 v2.18 (nothings/stb), compiled static so it
// stays private here. Its default filters (Catmull-Rom growing, Mitchell
// shrinking) are what models/ are trained against; unlike
// v0.97 it leaves an unchanged axis alone instead of blurring it.
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_STATIC
#include "stb_image_resize2.h"

bool image_resize(const uint8_t *src, int src_width, int src_height,
                  uint8_t *dst, int dst_width, int dst_height, int channels)
{
    return stbir_resize_uint8_linear(src, src_width, src_height, 0, dst, dst_width, dst_height, 0,
                                     (stbir_pixel_layout)channels) != NULL;
}
