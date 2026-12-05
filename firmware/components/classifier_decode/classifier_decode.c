#include "classifier_decode.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979f

// Digit models are 11-way; that is also the widest output either type has.
#define MAX_CLASSES 11

int classifier_output_count(classifier_type_t type)
{
    switch (type) {
    case CLASSIFIER_TYPE_DIGIT:
        return 11;
    case CLASSIFIER_TYPE_DIAL:
        return 2;
    }
    return 0;
}

bool classifier_argmax(const float *probabilities, int count, int *out_index, float *out_confidence)
{
    if (count <= 0) {
        return false;
    }

    int best_index = 0;
    float best_value = probabilities[0];
    for (int i = 1; i < count; i++) {
        if (probabilities[i] > best_value) {
            best_value = probabilities[i];
            best_index = i;
        }
    }

    *out_index = best_index;
    *out_confidence = best_value;
    return true;
}

// Exports ending in a plain Dense layer emit logits; softmax them so the
// confidence is a probability either way.
static void to_probabilities(const float *in, int count, float *out)
{
    float sum = 0.0f;
    bool in_range = true;
    for (int i = 0; i < count; i++) {
        in_range = in_range && in[i] >= -1e-3f && in[i] <= 1.001f;
        sum += in[i];
    }
    if (in_range && fabsf(sum - 1.0f) < 0.01f) {
        memcpy(out, in, (size_t)count * sizeof(float));
        return;
    }

    float max = in[0];
    for (int i = 1; i < count; i++) {
        max = in[i] > max ? in[i] : max;
    }
    float total = 0.0f;
    for (int i = 0; i < count; i++) {
        out[i] = expf(in[i] - max);
        total += out[i];
    }
    for (int i = 0; i < count; i++) {
        out[i] /= total;
    }
}

bool classifier_decode(classifier_type_t type, const float *outputs, int count, float *out_value,
                       float *out_confidence)
{
    if (count != classifier_output_count(type)) {
        return false;
    }

    if (type == CLASSIFIER_TYPE_DIGIT) {
        float probabilities[MAX_CLASSES];
        to_probabilities(outputs, count, probabilities);
        int index;
        classifier_argmax(probabilities, count, &index, out_confidence);
        *out_value = index < 10 ? (float)index : NAN; // 10 = "N"
        return true;
    }

    // Dial: out[0] = sin, out[1] = cos of the needle angle.
    float turn = fmodf(atan2f(outputs[0], outputs[1]) / (2.0f * PI_F) + 2.0f, 1.0f);
    *out_value = turn * 360.0f;
    // A confident prediction lands on the unit circle; the distance from
    // it is the only uncertainty signal a sin/cos head has.
    float magnitude = hypotf(outputs[0], outputs[1]);
    *out_confidence = fmaxf(0.0f, 1.0f - fabsf(1.0f - magnitude));
    return true;
}
