#include <string.h>

#include "unity.h"

#include "image_pipeline.h"

TEST_CASE("resize keeps a flat image flat when shrinking and enlarging", "[resize]")
{
    uint8_t big[40 * 40 * 3];
    memset(big, 137, sizeof(big));
    uint8_t small[10 * 10 * 3];
    TEST_ASSERT_TRUE(image_resize(big, 40, 40, small, 10, 10, 3));
    for (int i = 0; i < (int)sizeof(small); i++) {
        TEST_ASSERT_EQUAL_UINT8(137, small[i]);
    }

    uint8_t up[30 * 30 * 3];
    TEST_ASSERT_TRUE(image_resize(small, 10, 10, up, 30, 30, 3));
    for (int i = 0; i < (int)sizeof(up); i++) {
        TEST_ASSERT_EQUAL_UINT8(137, up[i]);
    }
}

TEST_CASE("shrinking filters fine detail instead of picking pixels", "[resize]")
{
    // Alternating 0/200 columns: nearest-neighbor would return all 0 or
    // all 200; Mitchell averages them.
    uint8_t src[16 * 4];
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 16; x++) {
            src[y * 16 + x] = (x % 2) ? 200 : 0;
        }
    }
    uint8_t dst[8 * 2];
    TEST_ASSERT_TRUE(image_resize(src, 16, 4, dst, 8, 2, 1));
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_UINT8_WITHIN(30, 100, dst[i]);
    }
}
