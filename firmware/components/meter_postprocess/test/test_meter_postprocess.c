#include <math.h>

#include "unity.h"

#include "meter_postprocess.h"

TEST_CASE("a higher digit cannot step up before the position below rolls over", "[meter_postprocess]")
{
    // 117.5 -> the ones digit reads 8 but the analog tenths still read .5.
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 117.5, meter_postprocess_rollover(118.5, true, 117.5));
    // 117.9 -> 118.1 is a real roll-over, left alone.
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 118.1, meter_postprocess_rollover(118.1, true, 117.9));
}

TEST_CASE("a missed step-up is added when the position below did roll over", "[meter_postprocess]")
{
    // The tenths went 9 -> 0 but the ones digit is still 7: it must be 8.
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 118.0, meter_postprocess_rollover(117.0, true, 117.9));
    // Same one place up: 120.9 -> 120.0 must become 121.0.
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 121.0, meter_postprocess_rollover(120.0, true, 120.9));
}

TEST_CASE("the first reading becomes the baseline", "[meter_postprocess]")
{
    meter_postprocess_config_t cfg = { .use_previous = true, .max_rate = 0.05 };
    meter_postprocess_state_t state = { 0 };
    double value;
    TEST_ASSERT_EQUAL(METER_PP_BASELINE,
                      meter_postprocess_apply(&cfg, &state, 42.0, 1000, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(42.0, value);
    TEST_ASSERT_TRUE(state.valid);
    TEST_ASSERT_EQUAL_DOUBLE(42.0, state.value);
}

TEST_CASE("a change larger than max_rate is rejected and the previous value kept", "[meter_postprocess]")
{
    meter_postprocess_config_t cfg = { .use_previous = true, .max_rate = 0.05 };
    meter_postprocess_state_t state = { .valid = true, .value = 100.0, .timestamp = 1000 };
    double value;
    TEST_ASSERT_EQUAL(METER_PP_RATE_TOO_HIGH,
                      meter_postprocess_apply(&cfg, &state, 100.2, 1060, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(100.0, value);
    TEST_ASSERT_EQUAL_DOUBLE(100.0, state.value);
    TEST_ASSERT_EQUAL_INT64(1000, state.timestamp);

    TEST_ASSERT_EQUAL(METER_PP_ACCEPTED,
                      meter_postprocess_apply(&cfg, &state, 100.04, 1120, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(100.04, value);
}

TEST_CASE("a decrease is rejected unless negative rates are allowed", "[meter_postprocess]")
{
    meter_postprocess_state_t state = { .valid = true, .value = 100.0, .timestamp = 1000 };
    double value;

    meter_postprocess_config_t strict = { .use_previous = true };
    TEST_ASSERT_EQUAL(METER_PP_NEGATIVE_RATE,
                      meter_postprocess_apply(&strict, &state, 99.0, 1060, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(100.0, value);

    meter_postprocess_config_t loose = { .use_previous = true, .allow_negative_rate = true };
    TEST_ASSERT_EQUAL(METER_PP_ACCEPTED,
                      meter_postprocess_apply(&loose, &state, 99.0, 1120, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(99.0, value);
}

TEST_CASE("jitter within change_rate_threshold keeps the previous value", "[meter_postprocess]")
{
    meter_postprocess_config_t cfg = { .use_previous = true, .change_rate_threshold = 0.1 };
    meter_postprocess_state_t state = { .valid = true, .value = 100.0, .timestamp = 1000 };
    double value;
    TEST_ASSERT_EQUAL(METER_PP_UNCHANGED,
                      meter_postprocess_apply(&cfg, &state, 100.05, 1060, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(100.0, value);
    TEST_ASSERT_EQUAL_DOUBLE(100.0, state.value);

    TEST_ASSERT_EQUAL(METER_PP_ACCEPTED,
                      meter_postprocess_apply(&cfg, &state, 100.2, 1120, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(100.2, value);
}

TEST_CASE("a stored value older than pre_value_age_s is not used", "[meter_postprocess]")
{
    meter_postprocess_config_t cfg = { .use_previous = true, .max_rate = 0.05, .pre_value_age_s = 600 };
    meter_postprocess_state_t state = { .valid = true, .value = 100.0, .timestamp = 1000 };
    double value;
    // 20 minutes later: too old, so this read is a fresh baseline.
    TEST_ASSERT_EQUAL(METER_PP_BASELINE,
                      meter_postprocess_apply(&cfg, &state, 500.0, 2200, false, &value, NULL));
    TEST_ASSERT_EQUAL_DOUBLE(500.0, value);
}

TEST_CASE("the rollover check runs even without the previous-value gate", "[meter_postprocess]")
{
    meter_postprocess_config_t cfg = { .check_digit_increase = true };
    meter_postprocess_state_t state = { .valid = true, .value = 117.5, .timestamp = 1000 };
    double value;
    bool adjusted = false;
    TEST_ASSERT_EQUAL(METER_PP_ACCEPTED,
                      meter_postprocess_apply(&cfg, &state, 118.5, 1060, true, &value, &adjusted));
    TEST_ASSERT_EQUAL_DOUBLE(117.5, value);
    TEST_ASSERT_TRUE(adjusted);
}

TEST_CASE("status text is 'no error' when nothing fired", "[meter_postprocess]")
{
    char buf[160];
    meter_postprocess_report_t report = { .value_valid = true,
                                          .status = METER_PP_ACCEPTED,
                                          .raw_text = "117.432",
                                          .reported_value = 117.432 };
    meter_postprocess_status_text(&report, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("no error", buf);
}

TEST_CASE("status text reports a filled N with raw and published values", "[meter_postprocess]")
{
    char buf[160];
    meter_postprocess_report_t report = { .value_valid = true,
                                          .n_filled = true,
                                          .status = METER_PP_ACCEPTED,
                                          .raw_text = "11N.432",
                                          .reported_value = 117.432 };
    meter_postprocess_status_text(&report, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("N filled - Read: 11N.432 - Published: 117.432", buf);
}

TEST_CASE("status text reports a rollover correction", "[meter_postprocess]")
{
    char buf[160];
    meter_postprocess_report_t report = { .value_valid = true,
                                          .rollover_adjusted = true,
                                          .status = METER_PP_ACCEPTED,
                                          .raw_text = "118.432",
                                          .reported_value = 117.432 };
    meter_postprocess_status_text(&report, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Rollover - Read: 118.432 - Published: 117.432", buf);
}

TEST_CASE("status text combines reasons and names rejections", "[meter_postprocess]")
{
    char buf[160];
    meter_postprocess_report_t combined = { .value_valid = true,
                                            .n_filled = true,
                                            .rollover_adjusted = true,
                                            .status = METER_PP_ACCEPTED,
                                            .raw_text = "11N.432",
                                            .reported_value = 117.432 };
    meter_postprocess_status_text(&combined, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("N filled + Rollover - Read: 11N.432 - Published: 117.432", buf);

    meter_postprocess_report_t negative = { .value_valid = true,
                                            .status = METER_PP_NEGATIVE_RATE,
                                            .raw_text = "11.432",
                                            .reported_value = 117.2932 };
    meter_postprocess_status_text(&negative, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Neg. Rate - Read: 11.432 - Published: 117.2932", buf);

    meter_postprocess_report_t too_high = { .value_valid = true,
                                            .status = METER_PP_RATE_TOO_HIGH,
                                            .raw_text = "500",
                                            .reported_value = 117.2932 };
    meter_postprocess_status_text(&too_high, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Rate too high - Read: 500 - Published: 117.2932", buf);
}

TEST_CASE("status text reports a reading that never composed", "[meter_postprocess]")
{
    char buf[160];
    meter_postprocess_report_t report = { .value_valid = false, .raw_text = "11N.432" };
    meter_postprocess_status_text(&report, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("No value - Read: 11N.432", buf);
}

TEST_CASE("status helpers classify the outcomes", "[meter_postprocess]")
{
    TEST_ASSERT_TRUE(meter_postprocess_status_accepted(METER_PP_BASELINE));
    TEST_ASSERT_TRUE(meter_postprocess_status_accepted(METER_PP_ACCEPTED));
    TEST_ASSERT_TRUE(meter_postprocess_status_accepted(METER_PP_UNCHANGED));
    TEST_ASSERT_FALSE(meter_postprocess_status_accepted(METER_PP_RATE_TOO_HIGH));
    TEST_ASSERT_FALSE(meter_postprocess_status_accepted(METER_PP_NEGATIVE_RATE));
    TEST_ASSERT_EQUAL_STRING("rate_too_high", meter_postprocess_status_name(METER_PP_RATE_TOO_HIGH));
}
