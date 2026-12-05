#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// What a model reads. The model slot it was loaded from fixes the type, so
// nothing is inferred from tensor shapes: a model whose output count does
// not match its slot is rejected at load.
// Pure C, no dependencies, so this stays host-testable without tflite-micro.
typedef enum {
    CLASSIFIER_TYPE_DIGIT, // 11 outputs: 0-9 + "N" (edge-clipped or mid-roll)
    CLASSIFIER_TYPE_DIAL,  // 2 outputs: sin/cos of the needle angle
} classifier_type_t;

// Outputs a model of this type must have, 0 for an unknown type.
int classifier_output_count(classifier_type_t type);

// argmax: winning index + value. False if count <= 0. Ties go to the lowest index.
bool classifier_argmax(const float *probabilities, int count, int *out_index, float *out_confidence);

// Raw model outputs -> value + confidence (0..1). Digits give the digit
// (NAN for "N"); dials give the needle angle in degrees (0 = up,
// clockwise) -- turning that angle into a reading is per-ROI
// configuration, not the model's job. Class outputs may be probabilities
// or logits. False if count doesn't fit the type.
bool classifier_decode(classifier_type_t type, const float *outputs, int count, float *out_value,
                       float *out_confidence);

#ifdef __cplusplus
}
#endif
