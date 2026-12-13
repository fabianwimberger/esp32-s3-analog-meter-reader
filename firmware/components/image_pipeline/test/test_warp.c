#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "image_pipeline.h"

TEST_CASE("view map for 0 degrees is the identity", "[warp]")
{
    int vw, vh;
    img_affine_t m = image_view_to_frame(40, 30, 0.0f, false, &vw, &vh);
    TEST_ASSERT_EQUAL_INT(40, vw);
    TEST_ASSERT_EQUAL_INT(30, vh);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1.0f, m.a);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0f, m.b);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0f, m.c);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0f, m.d);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1.0f, m.e);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.0f, m.f);
}

TEST_CASE("view for 90 degrees swaps dimensions and turns the image clockwise", "[warp]")
{
    // 4x2 frame:  0 1 2 3
    //             4 5 6 7
    uint8_t frame[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    int vw, vh;
    img_affine_t m = image_view_to_frame(4, 2, 90.0f, false, &vw, &vh);
    TEST_ASSERT_EQUAL_INT(2, vw);
    TEST_ASSERT_EQUAL_INT(4, vh);

    uint8_t view[8];
    TEST_ASSERT_EQUAL_INT(0, image_warp_bilinear(frame, 4, 2, 1, &m, 0, 0, vw, vh, 255, view));
    uint8_t expected[8] = { 4, 0, 5, 1, 6, 2, 7, 3 };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, view, 8);
}

TEST_CASE("mirror flips the view left-right without swapping dimensions", "[warp]")
{
    // 4x2 frame:  0 1 2 3
    //             4 5 6 7
    uint8_t frame[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    int vw, vh;
    img_affine_t m = image_view_to_frame(4, 2, 0.0f, true, &vw, &vh);
    TEST_ASSERT_EQUAL_INT(4, vw);
    TEST_ASSERT_EQUAL_INT(2, vh);

    uint8_t view[8];
    TEST_ASSERT_EQUAL_INT(0, image_warp_bilinear(frame, 4, 2, 1, &m, 0, 0, vw, vh, 255, view));
    uint8_t expected[8] = { 3, 2, 1, 0, 7, 6, 5, 4 };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, view, 8);
}

TEST_CASE("mirror is applied before the rotation, as in the web UI", "[warp]")
{
    // 4x2 frame:  0 1 2 3   mirrored:  3 2 1 0
    //             4 5 6 7              7 6 5 4
    uint8_t frame[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    int vw, vh;
    img_affine_t m = image_view_to_frame(4, 2, 90.0f, true, &vw, &vh);

    uint8_t view[8];
    TEST_ASSERT_EQUAL_INT(0, image_warp_bilinear(frame, 4, 2, 1, &m, 0, 0, vw, vh, 255, view));
    uint8_t expected[8] = { 7, 3, 6, 2, 5, 1, 4, 0 };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, view, 8);
}

TEST_CASE("a mirrored view turns clockwise for a positive angle", "[warp]")
{
    // Straight up from the center in the frame stays up when mirrored, so a
    // clockwise turn moves it to the right in the view.
    int vw, vh;
    img_affine_t m = image_view_to_frame(1601, 1201, 3.0f, true, &vw, &vh);
    float x = 800.0f + 400.0f * 0.0523360f; // sin 3 degrees
    float y = 600.0f - 400.0f * 0.9986295f; // cos 3 degrees
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 800.0f, m.a * x + m.b * y + m.c);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 200.0f, m.d * x + m.e * y + m.f);
}

TEST_CASE("warp with an integer translation copies pixels exactly", "[warp]")
{
    uint8_t src[5 * 5 * 3];
    for (int i = 0; i < (int)sizeof(src); i++) {
        src[i] = (uint8_t)(i * 7);
    }
    img_affine_t shift = { .a = 1, .b = 0, .c = 2, .d = 0, .e = 1, .f = 1 };
    uint8_t dst[2 * 2 * 3];
    TEST_ASSERT_EQUAL_INT(0, image_warp_bilinear(src, 5, 5, 3, &shift, 0, 0, 2, 2, 0, dst));
    for (int j = 0; j < 2; j++) {
        for (int i = 0; i < 2; i++) {
            TEST_ASSERT_EQUAL_UINT8_ARRAY(src + ((j + 1) * 5 + (i + 2)) * 3, dst + (j * 2 + i) * 3, 3);
        }
    }
}

TEST_CASE("warp samples between pixels bilinearly", "[warp]")
{
    uint8_t src[4] = { 0, 100, 100, 200 }; // 2x2
    img_affine_t half = { .a = 1, .b = 0, .c = 0.5f, .d = 0, .e = 1, .f = 0.5f };
    uint8_t dst;
    TEST_ASSERT_EQUAL_INT(0, image_warp_bilinear(src, 2, 2, 1, &half, 0, 0, 1, 1, 0, &dst));
    TEST_ASSERT_EQUAL_UINT8(100, dst);
}

TEST_CASE("warp fills and counts samples outside the source", "[warp]")
{
    uint8_t src[4] = { 10, 20, 30, 40 };
    img_affine_t identity = { .a = 1, .b = 0, .c = 0, .d = 0, .e = 1, .f = 0 };
    uint8_t dst[9];
    int outside = image_warp_bilinear(src, 2, 2, 1, &identity, 0, 0, 3, 3, 255, dst);
    TEST_ASSERT_EQUAL_INT(5, outside);
    TEST_ASSERT_EQUAL_UINT8(10, dst[0]);
    TEST_ASSERT_EQUAL_UINT8(40, dst[4]);
    TEST_ASSERT_EQUAL_UINT8(255, dst[2]);
    TEST_ASSERT_EQUAL_UINT8(255, dst[8]);
}

TEST_CASE("an unrotated view maps onto the frame one to one", "[warp]")
{
    int w, h;
    img_affine_t m = image_view_to_frame(1600, 1200, 0.0f, false, &w, &h);
    TEST_ASSERT_EQUAL_INT(1600, w);
    TEST_ASSERT_EQUAL_INT(1200, h);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 640.0f, m.a * 640 + m.b * 400 + m.c);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 400.0f, m.d * 640 + m.e * 400 + m.f);
}

TEST_CASE("mirroring flips x and keeps y", "[warp]")
{
    int w, h;
    img_affine_t m = image_view_to_frame(1600, 1200, 0.0f, true, &w, &h);
    TEST_ASSERT_EQUAL_INT(1600, w);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 1599.0f - 100.0f, m.a * 100 + m.b * 400 + m.c);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 400.0f, m.d * 100 + m.e * 400 + m.f);
}

// Streaming warp+resize must be byte-identical to warp-then-resize (the
// pipeline models are trained against), for every geometry.
static void assert_warp_resize_matches(const uint8_t *src, int src_w, int src_h, int channels,
                                       const img_affine_t *map, int x, int y, int w, int h, int dst_w, int dst_h)
{
    uint8_t *crop = (uint8_t *)malloc((size_t)w * (size_t)h * (size_t)channels);
    uint8_t *ref = (uint8_t *)malloc((size_t)dst_w * (size_t)dst_h * (size_t)channels);
    uint8_t *got = (uint8_t *)malloc((size_t)dst_w * (size_t)dst_h * (size_t)channels);
    TEST_ASSERT_NOT_NULL(crop);
    TEST_ASSERT_NOT_NULL(ref);
    TEST_ASSERT_NOT_NULL(got);

    int outside_ref = image_warp_bilinear(src, src_w, src_h, channels, map, x, y, w, h, 255, crop);
    TEST_ASSERT_TRUE(image_resize(crop, w, h, ref, dst_w, dst_h, channels));

    bool outside = false;
    TEST_ASSERT_TRUE(image_warp_resize(src, src_w, src_h, channels, map, x, y, w, h, 255, got, dst_w, dst_h,
                                       &outside));
    TEST_ASSERT_EQUAL_INT(outside_ref > 0, outside);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(ref, got, (size_t)dst_w * (size_t)dst_h * (size_t)channels);

    free(crop);
    free(ref);
    free(got);
}

static void fill_pattern(uint8_t *buf, size_t len, uint32_t seed)
{
    uint32_t s = seed;
    for (size_t i = 0; i < len; i++) {
        s = s * 1664525u + 1013904223u;
        buf[i] = (uint8_t)(s >> 24);
    }
}

TEST_CASE("streaming warp-resize matches warp-then-resize", "[warp_resize]")
{
    enum { W = 64, H = 48 };
    uint8_t *src = (uint8_t *)malloc((size_t)W * H * 3);
    TEST_ASSERT_NOT_NULL(src);
    fill_pattern(src, (size_t)W * H * 3, 12345u);

    int vw, vh;
    img_affine_t identity = image_view_to_frame(W, H, 0.0f, false, &vw, &vh);
    assert_warp_resize_matches(src, W, H, 3, &identity, 10, 8, 40, 30, 8, 6);

    // >8x downscale (stb scatter path): 52x52 -> 4x4 is 13x.
    assert_warp_resize_matches(src, W, H, 3, &identity, 6, 4, 52, 44, 4, 4);

    // Rotation -3 degrees + mirror, as configured on a real install.
    img_affine_t tilted = image_view_to_frame(W, H, -3.0f, true, &vw, &vh);
    assert_warp_resize_matches(src, W, H, 3, &tilted, 8, 6, 48, 38, 12, 10);

    // 90 degree rotation swaps the view axes.
    img_affine_t turned = image_view_to_frame(W, H, 90.0f, false, &vw, &vh);
    assert_warp_resize_matches(src, W, H, 3, &turned, 4, 10, 40, 30, 8, 8);

    // Upscale.
    assert_warp_resize_matches(src, W, H, 3, &identity, 20, 14, 20, 16, 40, 32);

    // Rect partly outside the frame: fill must match and outside must flag.
    assert_warp_resize_matches(src, W, H, 3, &identity, 50, 36, 30, 24, 6, 5);

    free(src);
}

TEST_CASE("streaming warp-resize matches for grayscale odd sizes", "[warp_resize]")
{
    enum { W = 37, H = 29 };
    uint8_t src[W * H];
    fill_pattern(src, sizeof(src), 6789u);
    int vw, vh;
    img_affine_t m = image_view_to_frame(W, H, 12.0f, true, &vw, &vh);
    assert_warp_resize_matches(src, W, H, 1, &m, 3, 4, 29, 21, 7, 5);
}
