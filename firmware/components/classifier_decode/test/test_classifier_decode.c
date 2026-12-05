#include <math.h>

#include "unity.h"

#include "classifier_decode.h"

TEST_CASE("each type has a fixed output count", "[classifier_decode]")
{
    TEST_ASSERT_EQUAL_INT(11, classifier_output_count(CLASSIFIER_TYPE_DIGIT));
    TEST_ASSERT_EQUAL_INT(2, classifier_output_count(CLASSIFIER_TYPE_DIAL));
}

TEST_CASE("argmax finds the winning index and its value", "[classifier_decode]")
{
    float probs[] = { 0.1f, 0.05f, 0.7f, 0.15f };
    int index;
    float confidence;
    bool ok = classifier_argmax(probs, 4, &index, &confidence);

    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_INT(2, index);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.7f, confidence);
}

TEST_CASE("argmax breaks ties by keeping the first (lowest-index) maximum", "[classifier_decode]")
{
    float probs[] = { 0.5f, 0.5f, 0.0f };
    int index;
    float confidence;
    bool ok = classifier_argmax(probs, 3, &index, &confidence);

    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_INT(0, index);
}

TEST_CASE("argmax rejects an empty array", "[classifier_decode]")
{
    float probs[] = { 0.0f };
    int index;
    float confidence;
    bool ok = classifier_argmax(probs, 0, &index, &confidence);

    TEST_ASSERT_FALSE(ok);
}

TEST_CASE("a digit decodes to the winning class and its probability", "[classifier_decode]")
{
    float probs[11] = { 0 };
    probs[7] = 0.9f;
    probs[3] = 0.1f;
    float value, confidence;
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIGIT, probs, 11, &value, &confidence));
    TEST_ASSERT_EQUAL_FLOAT(7.0f, value);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.9f, confidence);
}

TEST_CASE("digit logits are softmaxed into a probability", "[classifier_decode]")
{
    float logits[11] = { 0 };
    logits[4] = 5.0f;
    logits[2] = -3.0f;
    float value, confidence;
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIGIT, logits, 11, &value, &confidence));
    TEST_ASSERT_EQUAL_FLOAT(4.0f, value);
    TEST_ASSERT_TRUE(confidence > 0.9f && confidence < 1.0f);
}

TEST_CASE("the digit \"N\" (mid-roll or clipped) decodes to NAN", "[classifier_decode]")
{
    float probs[11] = { 0 };
    probs[10] = 1.0f;
    float value, confidence;
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIGIT, probs, 11, &value, &confidence));
    TEST_ASSERT_TRUE(isnan(value));
}

TEST_CASE("sin/cos outputs decode to the needle angle in degrees", "[classifier_decode]")
{
    float value, confidence;
    float up[2] = { 0.0f, 1.0f };
    float right[2] = { 1.0f, 0.0f };
    float down[2] = { 0.0f, -1.0f };
    float left[2] = { -1.0f, 0.0f };
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIAL, up, 2, &value, &confidence));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 0.0f, value);
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, 1.0f, confidence);
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIAL, right, 2, &value, &confidence));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 90.0f, value);
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIAL, down, 2, &value, &confidence));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 180.0f, value);
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIAL, left, 2, &value, &confidence));
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 270.0f, value);
}

TEST_CASE("a full turn of sin/cos steps decodes to 3.6 degrees per step", "[classifier_decode]")
{
    // The training export encodes step k (0-99, up = 0, clockwise) as
    // [sin(2*pi*k/100), cos(2*pi*k/100)]; the firmware reports degrees.
    for (int k = 0; k < 100; k++) {
        float angle = ((float)k / 100.0f) * 2.0f * 3.14159265358979f;
        float outputs[2] = { sinf(angle), cosf(angle) };
        float value, confidence;
        TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIAL, outputs, 2, &value, &confidence));
        TEST_ASSERT_FLOAT_WITHIN(1e-2f, (float)k * 3.6f, value);
    }
}

TEST_CASE("a sin/cos pair off the unit circle lowers the confidence", "[classifier_decode]")
{
    float weak[2] = { 0.0f, 0.5f };
    float value, confidence;
    TEST_ASSERT_TRUE(classifier_decode(CLASSIFIER_TYPE_DIAL, weak, 2, &value, &confidence));
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, 0.5f, confidence);
}

TEST_CASE("decode rejects an output count that doesn't fit the type", "[classifier_decode]")
{
    float out[11] = { 0 };
    float value, confidence;
    TEST_ASSERT_FALSE(classifier_decode(CLASSIFIER_TYPE_DIAL, out, 11, &value, &confidence));
    TEST_ASSERT_FALSE(classifier_decode(CLASSIFIER_TYPE_DIGIT, out, 2, &value, &confidence));
}
