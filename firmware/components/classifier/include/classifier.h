#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "classifier_decode.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    classifier_type_t type;
    // Digit (NAN for "N") or needle angle in degrees, 0 = up, clockwise --
    // see classifier_decode().
    float value;
    float confidence; // 0..1
} classifier_result_t;

typedef struct classifier classifier_t;

// model_data is not copied and must outlive the classifier. The arena goes
// to PSRAM. expected_type is what the slot this model came from must read:
// a model whose input or output shape does not fit is rejected here rather
// than failing later on every read.
esp_err_t classifier_create(const uint8_t *model_data, size_t model_len, classifier_type_t expected_type,
                            classifier_t **out);

// Expected input dimensions, so callers know what size ROI to feed in.
void classifier_input_shape(const classifier_t *c, int *width, int *height, int *channels);

// Runs inference on image (row-major uint8, exactly input_shape size).
esp_err_t classifier_run(classifier_t *c, const uint8_t *image, classifier_result_t *out);

void classifier_destroy(classifier_t *c);

#ifdef __cplusplus
}
#endif
