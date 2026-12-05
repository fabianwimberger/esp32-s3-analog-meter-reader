#include "unity.h"

#include "image_pipeline.h"

TEST_CASE("pure white converts to 255", "[color]")
{
    uint8_t src[3] = { 255, 255, 255 };
    uint8_t dst[1];
    image_rgb888_to_gray8(src, 1, 1, dst);
    TEST_ASSERT_EQUAL_UINT8(255, dst[0]);
}

TEST_CASE("pure black converts to 0", "[color]")
{
    uint8_t src[3] = { 0, 0, 0 };
    uint8_t dst[1];
    image_rgb888_to_gray8(src, 1, 1, dst);
    TEST_ASSERT_EQUAL_UINT8(0, dst[0]);
}

TEST_CASE("converts a 2-pixel row using BT.601 luma weights", "[color]")
{
    // Pure red then pure green; BT.601: gray = 0.299R + 0.587G + 0.114B.
    uint8_t src[6] = { 255, 0, 0, 0, 255, 0 };
    uint8_t dst[2];
    image_rgb888_to_gray8(src, 2, 1, dst);
    TEST_ASSERT_UINT8_WITHIN(2, 76, dst[0]);  // 0.299 * 255 ~= 76
    TEST_ASSERT_UINT8_WITHIN(2, 150, dst[1]); // 0.587 * 255 ~= 150
}
