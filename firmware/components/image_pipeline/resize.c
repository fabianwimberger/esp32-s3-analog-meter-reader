#include "image_pipeline.h"

#include <stdlib.h>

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

// --- Streaming warp + resize --------------------------------------------
//
// The native-size warp crop is produced on demand, one row at a time, via
// stb_image_resize2's input callback, so a large window never needs a
// native crop buffer next to the retained decoded frame. The callback
// returns rows of the exact image image_warp_bilinear would produce, and
// the extended API mirrors stbir_resize_uint8_linear's settings, so the
// output is byte-identical to warp-then-resize.

typedef struct {
    const uint8_t *src;
    int src_width;
    int src_height;
    int channels;
    img_affine_t map;
    int x0;
    int y0;
    int width;
    int height;
    uint8_t fill;
    uint8_t *row; // one warped native row, width * channels
    int cached_y;
} warp_resize_ctx_t;

static void const *warp_resize_row_cb(void *optional_output, void const *input_ptr, int num_pixels, int x, int y,
                                      void *context)
{
    (void)optional_output;
    (void)input_ptr;
    (void)num_pixels;
    warp_resize_ctx_t *ctx = (warp_resize_ctx_t *)context;
    int row = y < 0 ? 0 : (y >= ctx->height ? ctx->height - 1 : y);
    if (row != ctx->cached_y) {
        image_warp_row(ctx->src, ctx->src_width, ctx->src_height, ctx->channels, &ctx->map, ctx->x0, ctx->y0,
                       ctx->width, row, ctx->fill, ctx->row);
        ctx->cached_y = row;
    }
    return ctx->row + (size_t)x * (size_t)ctx->channels;
}

// Affine extrema over the rect's pixel centers occur at its corners, so
// this matches image_warp_bilinear's outside count being nonzero.
static bool rect_outside_frame(const img_affine_t *map, int x0, int y0, int width, int height, int src_width,
                               int src_height)
{
    float max_x = (float)(src_width - 1);
    float max_y = (float)(src_height - 1);
    const int xs[2] = { x0, x0 + width - 1 };
    const int ys[2] = { y0, y0 + height - 1 };
    for (int k = 0; k < 4; k++) {
        float x = (float)xs[k & 1];
        float y = (float)ys[(k >> 1) & 1];
        float sx = map->a * x + map->b * y + map->c;
        float sy = map->d * x + map->e * y + map->f;
        if (!(sx >= 0.0f && sy >= 0.0f && sx <= max_x && sy <= max_y)) {
            return true;
        }
    }
    return false;
}

bool image_warp_resize(const uint8_t *src, int src_width, int src_height, int channels,
                       const img_affine_t *map, int x0, int y0, int width, int height,
                       uint8_t fill, uint8_t *dst, int dst_width, int dst_height, bool *outside)
{
    if (outside != NULL) {
        *outside = rect_outside_frame(map, x0, y0, width, height, src_width, src_height);
    }
    if (src == NULL || dst == NULL || width <= 0 || height <= 0 || dst_width <= 0 || dst_height <= 0 ||
        (channels != 1 && channels != 3)) {
        return false;
    }

    warp_resize_ctx_t ctx = {
        .src = src,
        .src_width = src_width,
        .src_height = src_height,
        .channels = channels,
        .map = *map,
        .x0 = x0,
        .y0 = y0,
        .width = width,
        .height = height,
        .fill = fill,
        .cached_y = -1,
    };
    ctx.row = (uint8_t *)malloc((size_t)width * (size_t)channels);
    if (ctx.row == NULL) {
        return false;
    }

    STBIR_RESIZE resize;
    stbir_resize_init(&resize, NULL, width, height, 0, dst, dst_width, dst_height, 0,
                      (stbir_pixel_layout)channels, STBIR_TYPE_UINT8);
    stbir_set_pixel_callbacks(&resize, warp_resize_row_cb, NULL);
    stbir_set_user_data(&resize, &ctx);
    int ok = stbir_resize_extended(&resize);

    free(ctx.row);
    return ok != 0;
}
