#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "classifier.h"
#include "config_codec.h"
#include "image_pipeline.h"
#include "meter_postprocess.h"

typedef struct {
    classifier_type_t type;
    // Model output: digit (NAN for "N") or needle angle in degrees.
    float raw;
    // What the position contributes: the digit, or the angle mapped
    // through the ROI's analog scale.
    float value;
    float confidence;
} flow_roi_result_t;

typedef struct {
    // Every ROI was read ...
    bool ok;
    // ... and they compose into one reading (no ambiguous "N" digit).
    bool value_valid;
    double value;
    // Composed before post-processing (rollover / rate gates), for display.
    double raw_value;
    // The composed reading with a mid-roll "N" still in it, e.g. "11N.432".
    char raw_text[24];
    // A mid-roll "N" digit was filled from the previous reading.
    bool n_filled;
    // The digit-increase check changed the value.
    bool rollover_adjusted;
    // value_valid and the last-value gates accepted it, so `value` is a
    // reading worth publishing.
    bool reading_accepted;
    meter_postprocess_status_t postprocess_status;
    // Digits after the point worth reporting: matches the number of
    // windows below 1x (no invented sub-tick digit on the lowest dial).
    int precision;
    // Lowest ROI confidence.
    float confidence;
    int roi_count;
    flow_roi_result_t rois[CONFIG_MAX_ROIS];
} flow_result_t;

// Images of one read: the full frame exactly as captured, and each ROI
// crop at its native size after rotation -- before the resize to the
// model input, like AI-on-the-edge-device's logged ROI images.
// net_tftp only stores these; the device does nothing else with them.
typedef struct {
    uint8_t *full_jpeg;
    size_t full_jpeg_len;
    int roi_count;
    uint8_t *roi_jpeg[CONFIG_MAX_ROIS];
    size_t roi_jpeg_len[CONFIG_MAX_ROIS];
} flow_images_t;

void flow_images_free(flow_images_t *images);

// Uploaded models (see partitions.csv): the models partition holds one
// slot per ROI type, each a length-prefixed .tflite written by
// POST /model/update and mmapped at boot.
//
// The header is a u32 LE file length padded to 16 bytes, not a bare 4:
// the mmap is page-aligned, and TFLite Micro expects the flatbuffer
// (whose tensor data is aligned relative to the file start) at a
// 16-byte boundary.
typedef enum {
    FLOW_MODEL_DIGIT = 0,
    FLOW_MODEL_ANALOG,
    FLOW_MODEL_SLOTS,
} flow_model_slot_t;

#define FLOW_MODEL_PARTITION_LABEL "models"
#define FLOW_MODEL_PARTITION_SUBTYPE 0x40
#define FLOW_MODEL_HDR_LEN 16

// Must match partitions.csv: the digit slot then the analog slot, packed
// with no gap. 768KB fits dig-gen s1 (537 KiB); the analog slot carries
// the ~1.2MB ana-gen s1 model.
#define FLOW_MODEL_SLOT_SIZE_DIGIT (768 * 1024)
#define FLOW_MODEL_SLOT_SIZE_ANALOG (2560 * 1024 - FLOW_MODEL_SLOT_SIZE_DIGIT)

// Byte offset and size of a model slot inside the "models" partition.
size_t flow_model_slot_offset(flow_model_slot_t slot);
size_t flow_model_slot_size(flow_model_slot_t slot);

// Loads each slot's uploaded model when it passes the header check,
// loads cleanly and matches the slot's type (digit slot: 11-way digits;
// analog slot: sin/cos needle). A slot that fails stays empty and its
// windows report no reading; there is no fallback model. Call once at
// boot.
esp_err_t flow_controller_init(void);

// "uploaded", "none", or "none (uploaded model rejected)"; the serial log
// names the reason.
const char *flow_controller_model_source(flow_model_slot_t slot);

// Model input size; false when the slot has no model.
bool flow_controller_model_input(flow_model_slot_t slot, int *width, int *height);

// Forgets the last accepted reading used by post-processing, so the next
// read becomes the baseline. Call after the windows or scale change.
void flow_controller_reset_previous(void);

// Seeds the last accepted reading by hand, e.g. the meter's current value
// at install, so the first reading is gated against it instead of starting
// from nothing. Persisted like an accepted reading.
void flow_controller_set_previous(double value);

// Frees the retained decoded-frame and last-frame buffers. Call after a
// sensor-zoom change: the retained frame is sized for the old framesize
// tier, and growing it in place can fail on a fragmented heap (only a
// reboot recovered). Blocks until any in-flight read finishes.
void flow_controller_reset_buffers(void);

// Brackets a write to a model slot. begin waits for an in-flight read;
// if that slot's model is mmapped, ROIs using it fail until reboot,
// since its weights are being erased.
void flow_controller_begin_model_write(flow_model_slot_t slot);
void flow_controller_end_model_write(void);

// Reads the meter: one capture, every configured ROI rotated (bilinear),
// resized to its model's input (stb Mitchell/Catmull-Rom), classified,
// and composed. Reads are serialized. `images` may be NULL.
// The camera powers down `camera_linger_ms` after the read (0 = now).
esp_err_t flow_controller_run_once(flow_result_t *out, flow_images_t *images, uint32_t camera_linger_ms);

// The most recent successful read, for the overview page: its result, the
// value before it, when it ran (Unix seconds, 0 if the clock is unset) and
// how many reads have run since boot.
typedef struct {
    flow_result_t result;
    int64_t read_at_s;
    unsigned rounds;
    double previous_value;
    bool previous_valid;
} flow_status_t;

// Copies the last read into `out`; false when no read has succeeded yet.
// Never blocks on an in-flight camera read.
bool flow_controller_get_status(flow_status_t *out);

// Copies the most recent full-frame JPEG captured by a read into PSRAM
// without waking the camera or blocking on an in-flight read.
// Caller frees *out_jpeg with free(). False when no frame is cached yet.
bool flow_controller_get_last_frame(uint8_t **out_jpeg, size_t *out_len);

// Setup: JPEG of ROI `index` from a fresh frame -- native size, or
// resized to its model's input to show exactly what the model sees.
// Caller frees *out_jpeg with free(). ESP_ERR_NOT_FOUND for a bad index.
esp_err_t flow_controller_roi_preview(int index, bool resized, uint8_t **out_jpeg, size_t *out_len,
                                      uint32_t camera_linger_ms);

// Setup: reads ROI `index` from a fresh frame and returns the model's raw
// output -- the needle angle in degrees for a dial -- and confidence.
// Unlike a full read this leaves the last-reading state untouched, so
// calibration captures can't perturb post-processing.
esp_err_t flow_controller_roi_read(int index, float *out_angle, float *out_confidence, uint32_t camera_linger_ms);

// Training-data capture: one frame, then every window's crop, cropped and
// aligned exactly as a read does (and resized to its model input when
// `resized`), packed without re-encoding into one little-endian bundle:
//   char magic[4] = "SMP1"
//   u8 count
//   u8 reserved[3]
//   per window: u8 index, u8 type (0 digit, 1 analog), u16 width,
//               u16 height, u8 channels, u8 reserved, then
//               width * height * channels bytes, row-major, top-down.
// Gray models (channels 1) use the model's grayscale input; otherwise RGB
// triplets. type_filter: -1 for every window, 0 digits only, 1 analog
// only. The caller frees *out_buf with free(). ESP_ERR_NOT_FOUND when no
// window matches.
esp_err_t flow_controller_sample_crops(bool resized, int type_filter, uint8_t **out_buf, size_t *out_len,
                                       uint32_t camera_linger_ms);
