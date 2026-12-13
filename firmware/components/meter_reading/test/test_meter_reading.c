#include <math.h>

#include "unity.h"

#include "meter_reading.h"

TEST_CASE("a full-turn clockwise dial maps angle degrees to 0-10", "[meter_reading]")
{
    meter_analog_scale_t dial = { .min_angle = 0, .max_angle = 0, .min_value = 0, .max_value = 10 };
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, meter_analog_value(&dial, 0.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 2.5f, meter_analog_value(&dial, 90.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 9.9f, meter_analog_value(&dial, 356.4f));
}

TEST_CASE("a counterclockwise dial counts the other way", "[meter_reading]")
{
    meter_analog_scale_t dial = { .min_angle = 0, .max_angle = 0, .min_value = 0, .max_value = 10, .ccw = true };
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 7.5f, meter_analog_value(&dial, 90.0f));
}

TEST_CASE("a rotated zero shifts the scale", "[meter_reading]")
{
    meter_analog_scale_t dial = { .min_angle = 36, .max_angle = 36, .min_value = 0, .max_value = 10 };
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, meter_analog_value(&dial, 36.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 9.5f, meter_analog_value(&dial, 18.0f));
}

TEST_CASE("a partial gauge sweeping across 12 o'clock maps and snaps its dead zone", "[meter_reading]")
{
    // 0 at 7:30 (225 deg), 200 at 4:30 (135 deg), clockwise over the top.
    meter_analog_scale_t gauge = { .min_angle = 225.0f, .max_angle = 135.0f, .min_value = 0, .max_value = 200 };
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 0.0f, meter_analog_value(&gauge, 225.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 100.0f, meter_analog_value(&gauge, 0.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 200.0f, meter_analog_value(&gauge, 135.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 200.0f, meter_analog_value(&gauge, 162.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 0.0f, meter_analog_value(&gauge, 198.0f));
}

TEST_CASE("piecewise scale interpolates through intermediate points", "[meter_reading]")
{
    // 0..4 bar over the 270-degree sweep 225 -> 135 clockwise; marks at
    // 1/2/3 sit at 292.5 / 0 / 67.5 degrees.
    static const meter_scale_point_t points[] = { { 292.5f, 1 }, { 0.0f, 2 }, { 67.5f, 3 } };
    meter_analog_scale_t gauge = { .min_angle = 225.0f, .max_angle = 135.0f, .min_value = 0, .max_value = 4,
                                   .intermediates = points, .intermediate_count = 3 };
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 0.0f, meter_analog_value(&gauge, 225.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.0f, meter_analog_value(&gauge, 292.5f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 2.0f, meter_analog_value(&gauge, 0.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 3.0f, meter_analog_value(&gauge, 67.5f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 4.0f, meter_analog_value(&gauge, 135.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.5f, meter_analog_value(&gauge, 326.25f));
    // Dead-zone snapping is preserved.
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 200.0f / 50.0f, meter_analog_value(&gauge, 162.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 0.0f, meter_analog_value(&gauge, 198.0f));
}

TEST_CASE("piecewise scale departs from linear between points", "[meter_reading]")
{
    // The 2-bar mark sits 10 degrees past its linear position, so the
    // top of the dial reads low until the needle reaches it.
    static const meter_scale_point_t points[] = { { 292.5f, 1 }, { 10.0f, 2 }, { 67.5f, 3 } };
    meter_analog_scale_t gauge = { .min_angle = 225.0f, .max_angle = 135.0f, .min_value = 0, .max_value = 4,
                                   .intermediates = points, .intermediate_count = 3 };
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 1.87097f, meter_analog_value(&gauge, 0.0f));
}

TEST_CASE("piecewise full-turn and counterclockwise dials", "[meter_reading]")
{
    static const meter_scale_point_t points[] = { { 180.0f, 4 } };
    meter_analog_scale_t dial = { .min_angle = 0, .max_angle = 0, .min_value = 0, .max_value = 10,
                                  .intermediates = points, .intermediate_count = 1 };
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 2.0f, meter_analog_value(&dial, 90.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 4.0f, meter_analog_value(&dial, 180.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 7.0f, meter_analog_value(&dial, 270.0f));

    static const meter_scale_point_t ccw_points[] = { { 270.0f, 2 } };
    meter_analog_scale_t ccw_dial = { .min_angle = 0, .max_angle = 0, .min_value = 0, .max_value = 10,
                                      .ccw = true, .intermediates = ccw_points, .intermediate_count = 1 };
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 2.0f, meter_analog_value(&ccw_dial, 270.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 4.6667f, meter_analog_value(&ccw_dial, 180.0f));
}

TEST_CASE("invalid intermediate points fall back to the linear scale", "[meter_reading]")
{
    // Offsets decrease (145 then 140): not a usable piecewise scale.
    static const meter_scale_point_t points[] = { { 10.0f, 50 }, { 5.0f, 100 } };
    meter_analog_scale_t gauge = { .min_angle = 225.0f, .max_angle = 135.0f, .min_value = 0, .max_value = 200,
                                   .intermediates = points, .intermediate_count = 2 };
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 100.0f, meter_analog_value(&gauge, 0.0f));
}

TEST_CASE("digit wheels compose into an integer or decimal reading", "[meter_reading]")
{
    meter_position_t integer[3] = { { false, 1, 2 }, { false, 2, 1 }, { false, 3, 0 } };
    double v;
    TEST_ASSERT_TRUE(meter_compose(integer, 3, &v));
    TEST_ASSERT_EQUAL_DOUBLE(123.0, v);

    meter_position_t decimal[3] = { { false, 1, 1 }, { false, 2, 0 }, { false, 3, -1 } };
    TEST_ASSERT_TRUE(meter_compose(decimal, 3, &v));
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 12.3, v);
}

TEST_CASE("a dial just short of its next digit reads the lower digit", "[meter_reading]")
{
    // 0 1 | dial 2.95 (x0.1) | dial 9.6 (x0.01): the x0.1 needle hasn't
    // reached 3 yet because the x0.01 dial is still at 9.6.
    meter_position_t p[4] = { { false, 0, 1 }, { false, 1, 0 }, { true, 2.95f, -1 }, { true, 9.6f, -2 } };
    double v;
    TEST_ASSERT_TRUE(meter_compose(p, 4, &v));
    TEST_ASSERT_DOUBLE_WITHIN(1e-5, 1.296, v);
}

TEST_CASE("a dial just past zero while the lower dial is high wraps back to 9", "[meter_reading]")
{
    meter_position_t p[2] = { { true, 0.05f, 0 }, { true, 9.5f, -1 } };
    double v;
    TEST_ASSERT_TRUE(meter_compose(p, 2, &v));
    TEST_ASSERT_DOUBLE_WITHIN(1e-5, 9.95, v);
}

TEST_CASE("a single analog gauge keeps its mapped value", "[meter_reading]")
{
    meter_position_t p[1] = { { true, 137.5f, 0 } };
    double v;
    TEST_ASSERT_TRUE(meter_compose(p, 1, &v));
    TEST_ASSERT_DOUBLE_WITHIN(1e-5, 137.5, v);
}

TEST_CASE("an ambiguous digit fails the reading", "[meter_reading]")
{
    meter_position_t p[2] = { { false, NAN, 1 }, { false, 4, 0 } };
    double v;
    TEST_ASSERT_FALSE(meter_compose(p, 2, &v));
    TEST_ASSERT_FALSE(meter_compose(p, 0, &v));
}
