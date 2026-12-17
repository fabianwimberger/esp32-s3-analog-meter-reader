#include "flow_controller.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "camera_sensor.h"
#include "config_store.h"
#include "esp_jpeg_dec.h"
#include "img_converters.h"
#include "meter_reading.h"

static const char *TAG = "flow_controller";

// One read at a time: TFLite interpreters aren't reentrant, and
// GET /classify (httpd task) can overlap the periodic read task. Also
// guards s_cfg and the static patch buffers below.
static SemaphoreHandle_t s_lock;
static config_t s_cfg;

// Lightweight lock for non-blocking web UI reads (/status, /last_frame):
// held only to copy status or swap the cached frame pointer, never across
// camera wake-up or inference.
static SemaphoreHandle_t s_status_lock;

// The last accepted reading (one value, not a log). Loaded from NVS at
// boot and written back only when the value changes, so a 60s read
// cadence doesn't wear flash.
static meter_postprocess_state_t s_pp;

// Last successful read for the overview page; guarded by s_status_lock.
static flow_status_t s_status;

// Last decoded full-frame JPEG (in PSRAM) for instant Overview display
// without waking the camera; guarded by s_status_lock.
static uint8_t *s_last_frame;
static size_t s_last_frame_len;
static size_t s_last_frame_cap;

static const char TFLITE_FILE_ID[4] = { 'T', 'F', 'L', '3' };

typedef struct {
    classifier_t *classifier;
    const char *source;
    esp_partition_mmap_handle_t map;
    // Mmapped from its slot rather than embedded ...
    bool mapped;
    // ... and that slot was rewritten since: weights untrustworthy until reboot.
    bool stale;
} model_slot_t;

static model_slot_t s_models[FLOW_MODEL_SLOTS];
static const char *const SLOT_NAMES[FLOW_MODEL_SLOTS] = { "digit", "analog" };

#define JPEG_QUALITY 80

void flow_images_free(flow_images_t *images)
{
    if (images == NULL) {
        return;
    }
    heap_caps_free(images->full_jpeg);
    for (int i = 0; i < CONFIG_MAX_ROIS; i++) {
        heap_caps_free(images->roi_jpeg[i]);
    }
    memset(images, 0, sizeof(*images));
}

// Each slot reads exactly one kind of model: a bad upload must be rejected
// at load, not discovered on every read.
static classifier_type_t slot_type(flow_model_slot_t slot)
{
    return slot == FLOW_MODEL_DIGIT ? CLASSIFIER_TYPE_DIGIT : CLASSIFIER_TYPE_DIAL;
}

size_t flow_model_slot_offset(flow_model_slot_t slot)
{
    return slot == FLOW_MODEL_ANALOG ? FLOW_MODEL_SLOT_SIZE_DIGIT : 0;
}

size_t flow_model_slot_size(flow_model_slot_t slot)
{
    return slot == FLOW_MODEL_ANALOG ? FLOW_MODEL_SLOT_SIZE_ANALOG : FLOW_MODEL_SLOT_SIZE_DIGIT;
}

// ESP_OK with the slot's classifier set when it holds a model that
// passes the header check, loads, and fits the slot; anything else
// leaves it unmapped for the caller's fallback -- a bad upload must
// never keep the device from booting.
static esp_err_t load_uploaded(flow_model_slot_t slot, const esp_partition_t *part)
{
    model_slot_t *m = &s_models[slot];
    size_t base = flow_model_slot_offset(slot);
    size_t size = flow_model_slot_size(slot);
    if (part->size < base + size) {
        return ESP_ERR_NOT_FOUND;
    }

    // Header + the flatbuffer root (uoffset at file+0, "TFL3" file
    // identifier at file+4).
    uint8_t hdr[FLOW_MODEL_HDR_LEN + 8];
    esp_err_t err = esp_partition_read(part, base, hdr, sizeof(hdr));
    if (err != ESP_OK) {
        return err;
    }
    size_t file_len = (size_t)hdr[0] | ((size_t)hdr[1] << 8) | ((size_t)hdr[2] << 16) | ((size_t)hdr[3] << 24);
    if (file_len <= 8 || file_len > size - FLOW_MODEL_HDR_LEN ||
        memcmp(hdr + FLOW_MODEL_HDR_LEN + 4, TFLITE_FILE_ID, 4) != 0) {
        return ESP_ERR_NOT_FOUND;
    }

    const void *mapped = NULL;
    err = esp_partition_mmap(part, base, FLOW_MODEL_HDR_LEN + file_len, ESP_PARTITION_MMAP_DATA, &mapped, &m->map);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s model mmap failed (%s)", SLOT_NAMES[slot], esp_err_to_name(err));
        return err;
    }

    err = classifier_create((const uint8_t *)mapped + FLOW_MODEL_HDR_LEN, file_len, slot_type(slot),
                            &m->classifier);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uploaded %s model (%u bytes) rejected (%s) -- upload a fixed one", SLOT_NAMES[slot],
                 (unsigned)file_len, esp_err_to_name(err));
        esp_partition_munmap(m->map);
        return err;
    }

    ESP_LOGI(TAG, "using uploaded %s model (%u bytes)", SLOT_NAMES[slot], (unsigned)file_len);
    m->mapped = true;
    m->source = "uploaded";
    return ESP_OK;
}

esp_err_t flow_controller_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_status_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL || s_status_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    double value;
    int64_t timestamp;
    if (config_store_load_prevalue(&value, &timestamp) == ESP_OK) {
        s_pp.valid = true;
        s_pp.value = value;
        s_pp.timestamp = timestamp;
        s_status.previous_valid = true;
        s_status.previous_value = value;
    }

    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, FLOW_MODEL_PARTITION_SUBTYPE,
                                                           FLOW_MODEL_PARTITION_LABEL);
    for (int slot = 0; slot < FLOW_MODEL_SLOTS; slot++) {
        esp_err_t err = part != NULL ? load_uploaded((flow_model_slot_t)slot, part) : ESP_ERR_NOT_FOUND;
        if (err == ESP_OK) {
            continue;
        }
        // No embedded fallback: the model is whatever was trained for this
        // meter and uploaded, so an empty slot means reads fail with a
        // reason the UI shows instead of silently running someone else's.
        s_models[slot].source = err != ESP_ERR_NOT_FOUND ? "none (uploaded model rejected)" : "none";
    }
    return ESP_OK;
}

const char *flow_controller_model_source(flow_model_slot_t slot)
{
    return s_models[slot].source;
}

void flow_controller_reset_previous(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_pp, 0, sizeof(s_pp));
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    s_status.previous_valid = false;
    s_status.previous_value = 0.0;
    xSemaphoreGive(s_status_lock);
    xSemaphoreGive(s_lock);

    esp_err_t err = config_store_clear_prevalue();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "failed to clear the stored last reading: %s", esp_err_to_name(err));
    }
}

void flow_controller_set_previous(double value)
{
    int64_t now = (int64_t)time(NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pp.valid = true;
    s_pp.value = value;
    s_pp.timestamp = now;
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    s_status.previous_valid = true;
    s_status.previous_value = value;
    xSemaphoreGive(s_status_lock);
    xSemaphoreGive(s_lock);

    esp_err_t err = config_store_save_prevalue(value, now);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "failed to store the seeded reading: %s", esp_err_to_name(err));
    }
}

bool flow_controller_model_input(flow_model_slot_t slot, int *width, int *height)
{
    if (s_models[slot].classifier == NULL) {
        return false;
    }
    int channels;
    classifier_input_shape(s_models[slot].classifier, width, height, &channels);
    return true;
}

void flow_controller_begin_model_write(flow_model_slot_t slot)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_models[slot].mapped) {
        s_models[slot].stale = true;
    }
}

void flow_controller_end_model_write(void)
{
    xSemaphoreGive(s_lock);
}

static model_slot_t *model_for(const config_roi_t *roi)
{
    return &s_models[roi->type == CONFIG_ROI_ANALOG ? FLOW_MODEL_ANALOG : FLOW_MODEL_DIGIT];
}

// One decoded frame for the life of the process. Allocating and freeing a
// 1600x1200x3 buffer per read fragmented PSRAM until a later read could no
// longer find 5.5 MB contiguous, which showed up as a failed read.
static uint8_t *s_frame;
static size_t s_frame_bytes;

static uint8_t *frame_buffer(size_t bytes)
{
    if (s_frame != NULL && s_frame_bytes >= bytes) {
        return s_frame;
    }
    heap_caps_free(s_frame);
    s_frame = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM);
    if (s_frame == NULL && s_status_lock != NULL) {
        // Growing failed: the cached Overview JPEG may be bisecting the
        // heap. Drop it and retry once before giving up.
        xSemaphoreTake(s_status_lock, portMAX_DELAY);
        heap_caps_free(s_last_frame);
        s_last_frame = NULL;
        s_last_frame_len = 0;
        s_last_frame_cap = 0;
        xSemaphoreGive(s_status_lock);
        s_frame = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM);
        if (s_frame != NULL) {
            ESP_LOGW(TAG, "frame buffer grow succeeded after dropping the cached frame");
        }
    }
    s_frame_bytes = s_frame != NULL ? bytes : 0;
    if (s_frame == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the %u-byte RGB frame", (unsigned)bytes);
    }
    return s_frame;
}

void flow_controller_reset_buffers(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    heap_caps_free(s_frame);
    s_frame = NULL;
    s_frame_bytes = 0;
    if (s_status_lock != NULL) {
        xSemaphoreTake(s_status_lock, portMAX_DELAY);
        heap_caps_free(s_last_frame);
        s_last_frame = NULL;
        s_last_frame_len = 0;
        s_last_frame_cap = 0;
        xSemaphoreGive(s_status_lock);
    }
    xSemaphoreGive(s_lock);
}

// esp_new_jpeg's SIMD decoder: a UXGA frame in a fraction of TJpgDec's
// time. RGB888 out, R,G,B order, into the shared frame buffer.
static bool decode_jpeg(const uint8_t *jpeg, size_t len, uint8_t **out_rgb)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder;
    jpeg_error_t ret = jpeg_dec_open(&config, &decoder);
    if (ret != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "decoder open failed: %d", (int)ret);
        return false;
    }
    jpeg_dec_io_t io = { .inbuf = (uint8_t *)jpeg, .inbuf_len = (int)len };
    jpeg_dec_header_info_t info;
    int out_len = 0;
    ret = jpeg_dec_parse_header(decoder, &io, &info);
    if (ret != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "header parse failed: %d (%u bytes)", (int)ret, (unsigned)len);
        jpeg_dec_close(decoder);
        return false;
    }
    ret = jpeg_dec_get_outbuf_len(decoder, &out_len);
    if (ret != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "outbuf size failed: %d", (int)ret);
        jpeg_dec_close(decoder);
        return false;
    }
    uint8_t *rgb = frame_buffer((size_t)out_len);
    if (rgb == NULL) {
        jpeg_dec_close(decoder);
        return false;
    }
    io.outbuf = rgb;
    ret = jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);
    if (ret != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "decode failed: %d (out %d)", (int)ret, out_len);
        return false;
    }
    *out_rgb = rgb;
    return true;
}

static void cache_last_frame(const uint8_t *jpeg, size_t len)
{
    if (jpeg == NULL || len == 0 || s_status_lock == NULL) {
        return;
    }
    // Grow-only retained buffer (single writer: reads run under s_lock).
    // Reusing it when it fits avoids an alloc/free cycle per read, which
    // fragments PSRAM next to the retained decoded frame.
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    bool fits = s_last_frame != NULL && s_last_frame_cap >= len;
    xSemaphoreGive(s_status_lock);
    if (fits) {
        xSemaphoreTake(s_status_lock, portMAX_DELAY);
        memcpy(s_last_frame, jpeg, len);
        s_last_frame_len = len;
        xSemaphoreGive(s_status_lock);
        return;
    }
    uint8_t *grown = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (grown == NULL) {
        return;
    }
    memcpy(grown, jpeg, len);
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    uint8_t *old = s_last_frame;
    s_last_frame = grown;
    s_last_frame_len = len;
    s_last_frame_cap = len;
    xSemaphoreGive(s_status_lock);
    heap_caps_free(old);
}

static void drop_last_frame(void)
{
    if (s_status_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    heap_caps_free(s_last_frame);
    s_last_frame = NULL;
    s_last_frame_len = 0;
    s_last_frame_cap = 0;
    xSemaphoreGive(s_status_lock);
}

// Captures a frame decoded to RGB888 (shared buffer, do not free), optionally
// keeping a copy of the JPEG exactly as captured.
static esp_err_t capture_rgb(uint8_t **out_rgb, int *out_width, int *out_height, uint8_t **jpeg_copy,
                             size_t *jpeg_len)
{
    // The first frame after a camera wake-up can be a truncated JPEG (the
    // sensor's first DMA fill lands while exposure is still changing), so
    // one bad decode retries with the next frame before failing the read.
    for (int attempt = 0; attempt < 2; attempt++) {
        camera_fb_t *fb = camera_sensor_capture();
        if (fb == NULL) {
            ESP_LOGE(TAG, "capture failed");
            return ESP_FAIL;
        }

        if (jpeg_copy != NULL) {
            uint8_t *copy = heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM);
            if (copy == NULL) {
                ESP_LOGE(TAG, "no PSRAM for the %u-byte full-frame JPEG copy", (unsigned)fb->len);
                camera_sensor_release(fb);
                return ESP_ERR_NO_MEM;
            }
            memcpy(copy, fb->buf, fb->len);
            *jpeg_copy = copy;
            *jpeg_len = fb->len;
        }

        int width = fb->width;
        int height = fb->height;
        uint8_t *rgb = NULL;
        bool decoded = decode_jpeg(fb->buf, fb->len, &rgb);
        if (decoded && jpeg_copy == NULL) {
            cache_last_frame(fb->buf, fb->len);
        }
        camera_sensor_release(fb);
        if (decoded) {
            *out_rgb = rgb;
            *out_width = width;
            *out_height = height;
            return ESP_OK;
        }
        ESP_LOGW(TAG, "JPEG decode failed (attempt %d)", attempt + 1);
        if (jpeg_copy != NULL) {
            heap_caps_free(*jpeg_copy);
            *jpeg_copy = NULL;
            *jpeg_len = 0;
        }
    }
    return ESP_FAIL;
}

// esp32-camera's fmt2jpg() reads RGB888 input as B,G,R, while
// decode_jpeg() yields R,G,B: swap (in place) before
// encoding so the JPEG shows the colors the model saw.
static bool encode_jpeg(uint8_t *rgb, int width, int height, uint8_t **out, size_t *out_len)
{
    size_t pixels = (size_t)width * height;
    for (size_t i = 0; i < pixels; i++) {
        uint8_t r = rgb[i * 3];
        rgb[i * 3] = rgb[i * 3 + 2];
        rgb[i * 3 + 2] = r;
    }
    uint8_t *jpg = NULL;
    size_t len = 0;
    if (!fmt2jpg(rgb, pixels * 3, (uint16_t)width, (uint16_t)height, PIXFORMAT_RGB888, JPEG_QUALITY, &jpg,
                 &len) ||
        jpg == NULL) {
        return false;
    }
    *out = jpg;
    *out_len = len;
    return true;
}

// Reference view -> frame map for this capture: the configured rotation
// and mirror. The camera is bolted to the meter, so there is nothing to
// re-align per capture.
static img_affine_t view_map(const config_t *cfg, int frame_width, int frame_height)
{
    int view_width, view_height;
    return image_view_to_frame(frame_width, frame_height, cfg->rotation_deg, cfg->mirror, &view_width,
                               &view_height);
}

// Streaming warp+resize into the model input, then classify. The native
// crop for TFTP is materialized separately after classification so a
// tight PSRAM budget can never fail the reading itself.
static esp_err_t read_roi(const config_roi_t *roi, const uint8_t *rgb, int frame_width, int frame_height,
                          const img_affine_t *map, flow_roi_result_t *res)
{
    model_slot_t *model = model_for(roi);
    if (model->classifier == NULL || model->stale) {
        ESP_LOGW(TAG, "ROI %s: no usable %s model", roi->name, roi->type == CONFIG_ROI_ANALOG ? "analog" : "digit");
        return ESP_ERR_INVALID_STATE;
    }

    int mw, mh, mc;
    classifier_input_shape(model->classifier, &mw, &mh, &mc);
    uint8_t *input = malloc((size_t)mw * mh * 3);
    if (input == NULL) {
        ESP_LOGE(TAG, "no memory for the %dx%d %s model input", mw, mh, roi->name);
        return ESP_ERR_NO_MEM;
    }

    bool outside = false;
    if (!image_warp_resize(rgb, frame_width, frame_height, 3, map, roi->rect.x, roi->rect.y, roi->rect.width,
                           roi->rect.height, 255, input, mw, mh, &outside)) {
        ESP_LOGE(TAG, "no memory to warp-resize the %s crop", roi->name);
        free(input);
        return ESP_ERR_NO_MEM;
    }
    if (outside) {
        ESP_LOGE(TAG, "ROI %s leaves the frame", roi->name);
        free(input);
        return ESP_ERR_INVALID_SIZE;
    }
    if (mc == 1) {
        // RGB -> gray in place: each gray byte lands at or before the
        // RGB triple it came from.
        image_rgb888_to_gray8(input, mw, mh, input);
    }

    classifier_result_t result;
    esp_err_t err = classifier_run(model->classifier, input, &result);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "inference failed for %s (%s)", roi->name, esp_err_to_name(err));
    }
    free(input);
    if (err != ESP_OK) {
        return err;
    }

    res->type = result.type;
    res->raw = result.value;
    res->confidence = result.confidence;
    if (roi->type == CONFIG_ROI_ANALOG && !isnan(result.value)) {
        meter_analog_scale_t scale = {
            .min_angle = roi->min_angle,
            .max_angle = roi->max_angle,
            .min_value = roi->min_value,
            .max_value = roi->max_value,
            .ccw = roi->ccw,
            .intermediates = (meter_scale_point_t *)roi->scale_points,
            .intermediate_count = roi->scale_point_count,
        };
        res->value = meter_analog_value(&scale, result.value);
    } else {
        res->value = result.value;
    }

    return ESP_OK;
}

static esp_err_t read_locked(const config_t *cfg, flow_result_t *out, flow_images_t *images)
{
    if (cfg->roi_count == 0) {
        ESP_LOGW(TAG, "no ROIs configured");
        return ESP_ERR_INVALID_STATE;
    }

    // A dial that opts into fractional decimals is the least significant
    // reading position: windows below it are ignored entirely.
    int eff_count = config_rois_effective_count(cfg->rois, cfg->roi_count);
    int cutoff = -1;
    for (int i = 0; i < cfg->roi_count; i++) {
        if (cfg->rois[i].type == CONFIG_ROI_ANALOG && cfg->rois[i].decimals > 0) {
            cutoff = i;
            break;
        }
    }

    int64_t started_us = esp_timer_get_time();
    uint8_t *rgb;
    int frame_width, frame_height;
    if (images != NULL) {
        // TFTP reads need room for native crops while the decoded frame is
        // alive; drop the cached Overview JPEG first and refresh it from
        // the full-frame copy after the crops are encoded.
        drop_last_frame();
    }
    esp_err_t err = capture_rgb(&rgb, &frame_width, &frame_height, images ? &images->full_jpeg : NULL,
                                images ? &images->full_jpeg_len : NULL);
    if (err != ESP_OK) {
        return err;
    }
    int64_t captured_us = esp_timer_get_time();

    img_affine_t map = view_map(cfg, frame_width, frame_height);

    meter_position_t positions[CONFIG_MAX_ROIS];
    uint8_t *crops[CONFIG_MAX_ROIS] = { 0 };
    int crop_width[CONFIG_MAX_ROIS] = { 0 };
    int crop_height[CONFIG_MAX_ROIS] = { 0 };
    out->confidence = 1.0f;
    for (int i = 0; i < eff_count && err == ESP_OK; i++) {
        err = read_roi(&cfg->rois[i], rgb, frame_width, frame_height, &map, &out->rois[i]);
        if (err == ESP_OK && images != NULL) {
            // Native-size crop for TFTP: extract while the decoded frame is
            // alive, but encode only after freeing the frame below.
            const config_roi_t *roi = &cfg->rois[i];
            int w = roi->rect.width;
            int h = roi->rect.height;
            uint8_t *crop = heap_caps_malloc((size_t)w * h * 3, MALLOC_CAP_SPIRAM);
            if (crop == NULL) {
                ESP_LOGW(TAG, "no PSRAM for the %dx%d %s crop -- read valid, no crop image", w, h, roi->name);
            } else if (image_warp_bilinear(rgb, frame_width, frame_height, 3, &map, roi->rect.x, roi->rect.y, w,
                                           h, 255, crop) > 0) {
                ESP_LOGE(TAG, "ROI %s leaves the frame", roi->name);
                heap_caps_free(crop);
                err = ESP_ERR_INVALID_SIZE;
            } else {
                crops[i] = crop;
                crop_width[i] = w;
                crop_height[i] = h;
            }
        }
        positions[i].continuous = cfg->rois[i].type == CONFIG_ROI_ANALOG;
        positions[i].value = out->rois[i].value;
        positions[i].place = cfg->rois[i].place;
        out->confidence = fminf(out->confidence, out->rois[i].confidence);
        // Inference runs for up to a couple of seconds per window with no
        // blocking call, which would starve this core's idle task and trip
        // its task watchdog; yield between windows instead.
        vTaskDelay(1);
    }
    if (err != ESP_OK) {
        for (int i = 0; i < eff_count; i++) {
            heap_caps_free(crops[i]);
        }
        if (images != NULL && images->full_jpeg != NULL) {
            cache_last_frame(images->full_jpeg, images->full_jpeg_len);
        }
        return err;
    }
    if (images != NULL) {
        // All classification and crop extraction is done. Drop the large
        // decoded frame before JPEG encoding so a big native crop (e.g. a
        // 690x690 dial from a 1600x1200 frame) still encodes in PSRAM.
        heap_caps_free(s_frame);
        s_frame = NULL;
        s_frame_bytes = 0;
        for (int i = 0; i < eff_count; i++) {
            if (crops[i] == NULL) {
                continue;
            }
            if (!encode_jpeg(crops[i], crop_width[i], crop_height[i], &images->roi_jpeg[i],
                             &images->roi_jpeg_len[i])) {
                ESP_LOGW(TAG, "ROI %s JPEG encode failed -- read valid, no crop image", cfg->rois[i].name);
            }
            heap_caps_free(crops[i]);
        }
        cache_last_frame(images->full_jpeg, images->full_jpeg_len);
    }
    ESP_LOGI(TAG, "read: capture+decode %lld ms, %d windows %lld ms", (captured_us - started_us) / 1000, eff_count,
             (esp_timer_get_time() - captured_us) / 1000);

    out->roi_count = eff_count;
    if (images != NULL) {
        images->roi_count = eff_count;
    }

    // The reading as read, with a mid-roll "N" kept, for the status line.
    int rp = 0;
    for (int i = 0; i < eff_count && rp < (int)sizeof(out->raw_text) - 2; i++) {
        if (cfg->rois[i].place < 0 && (i == 0 || cfg->rois[i - 1].place >= 0)) {
            out->raw_text[rp++] = '.';
        }
        float v = positions[i].value;
        out->raw_text[rp++] = isnan(v) ? 'N' : (char)('0' + (int)fmodf(floorf(fabsf(v)), 10.0f));
        int digit_pos = rp - 1;
        if (i == cutoff) {
            // Opted-in dial: append its fractional digits (the '.' is
            // already in when the dial sits below 1x).
            int d = cfg->rois[i].decimals;
            if (cfg->rois[i].place >= 0 && rp < (int)sizeof(out->raw_text) - 1) {
                out->raw_text[rp++] = '.';
            }
            if (isnan(v)) {
                for (int k = 0; k < d && rp < (int)sizeof(out->raw_text) - 1; k++) {
                    out->raw_text[rp++] = 'N';
                }
            } else {
                long scale = 1;
                for (int k = 0; k < d; k++) {
                    scale *= 10;
                }
                long frac = lround((double)(fabsf(v) - floorf(fabsf(v))) * (double)scale);
                if (frac >= scale) {
                    frac -= scale;
                    out->raw_text[digit_pos] = (char)('0' + (out->raw_text[digit_pos] - '0' + 1) % 10);
                }
                for (long div = scale / 10; div >= 1 && rp < (int)sizeof(out->raw_text) - 1; div /= 10) {
                    out->raw_text[rp++] = (char)('0' + (int)(frac / div));
                    frac %= div;
                }
            }
        }
    }
    out->raw_text[rp] = '\0';

    // An ambiguous "N" digit wheel falls back to the previous reading's
    // digit at that position (upstream's ErsetzteN). Digits only: a dial
    // is continuous, and a stale fraction would be a guess.
    out->n_filled = false;
    if (cfg->postprocess.use_previous && s_pp.valid) {
        for (int i = 0; i < eff_count; i++) {
            if (!positions[i].continuous && isnan(positions[i].value)) {
                positions[i].value = (float)meter_postprocess_digit_at(s_pp.value, cfg->rois[i].place);
                out->n_filled = true;
            }
        }
    }

    out->value_valid = meter_compose(positions, eff_count, &out->value);
    out->raw_value = out->value;
    out->precision = config_rois_precision(cfg->rois, cfg->roi_count);
    out->postprocess_status = METER_PP_ACCEPTED;
    out->reading_accepted = out->value_valid;
    bool pp_enabled = cfg->postprocess.use_previous || cfg->postprocess.check_digit_increase;
    if (out->value_valid && pp_enabled) {
        meter_postprocess_config_t pp = {
            .use_previous = cfg->postprocess.use_previous,
            .check_digit_increase = cfg->postprocess.check_digit_increase,
            .allow_negative_rate = cfg->postprocess.allow_negative_rate,
            .max_rate = cfg->postprocess.max_rate,
            .change_rate_threshold = cfg->postprocess.change_rate_threshold,
            .pre_value_age_s = cfg->postprocess.pre_value_age_s,
        };
        double before = s_pp.value;
        time_t now = time(NULL);
        out->postprocess_status = meter_postprocess_apply(&pp, &s_pp, out->value,
                                                          now > 0 ? (int64_t)now : 0,
                                                          positions[eff_count - 1].continuous, &out->value,
                                                          &out->rollover_adjusted);
        out->reading_accepted = meter_postprocess_status_accepted(out->postprocess_status);
        if (out->reading_accepted && s_pp.value != before) {
            esp_err_t saved = config_store_save_prevalue(s_pp.value, s_pp.timestamp);
            if (saved != ESP_OK) {
                ESP_LOGW(TAG, "failed to persist the last reading: %s", esp_err_to_name(saved));
            }
        }
    }
    out->ok = true;
    return ESP_OK;
}

bool flow_controller_get_status(flow_status_t *out)
{
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    bool valid = s_status.rounds > 0;
    if (out != NULL) {
        *out = s_status;
    }
    xSemaphoreGive(s_status_lock);
    return valid;
}

bool flow_controller_get_last_frame(uint8_t **out_jpeg, size_t *out_len)
{
    if (out_jpeg == NULL || out_len == NULL || s_status_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    if (s_last_frame == NULL || s_last_frame_len == 0) {
        xSemaphoreGive(s_status_lock);
        return false;
    }
    size_t len = s_last_frame_len;
    uint8_t *copy = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (copy != NULL) {
        memcpy(copy, s_last_frame, len);
    }
    xSemaphoreGive(s_status_lock);
    if (copy == NULL) {
        return false;
    }
    *out_jpeg = copy;
    *out_len = len;
    return true;
}

esp_err_t flow_controller_run_once(flow_result_t *out, flow_images_t *images, uint32_t camera_linger_ms)
{
    memset(out, 0, sizeof(*out));
    if (images != NULL) {
        memset(images, 0, sizeof(*images));
    }

    // Lock order everywhere: s_lock -> camera lock -> s_status_lock. The
    // camera session opens inside s_lock so a zoom-change buffer reset
    // can never race a session starting at the old framesize.
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = camera_sensor_session_begin();
    if (err != ESP_OK) {
        xSemaphoreGive(s_lock);
        return err;
    }
    config_store_load(&s_cfg);
    err = read_locked(&s_cfg, out, images);
    if (err == ESP_OK) {
        xSemaphoreTake(s_status_lock, portMAX_DELAY);
        s_status.result = *out;
        s_status.read_at_s = (int64_t)time(NULL);
        s_status.rounds++;
        s_status.previous_valid = s_pp.valid;
        s_status.previous_value = s_pp.value;
        xSemaphoreGive(s_status_lock);
    }
    camera_sensor_session_end(camera_linger_ms);
    xSemaphoreGive(s_lock);

    if (err != ESP_OK) {
        flow_images_free(images);
    }
    return err;
}

esp_err_t flow_controller_roi_read(int index, float *out_angle, float *out_confidence, uint32_t camera_linger_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = camera_sensor_session_begin();
    if (err != ESP_OK) {
        xSemaphoreGive(s_lock);
        return err;
    }
    config_store_load(&s_cfg);

    uint8_t *rgb = NULL;
    int frame_width, frame_height;
    if (index < 0 || index >= s_cfg.roi_count) {
        err = ESP_ERR_NOT_FOUND;
    } else if (s_cfg.rois[index].type != CONFIG_ROI_ANALOG) {
        err = ESP_ERR_INVALID_ARG;
    } else {
        err = capture_rgb(&rgb, &frame_width, &frame_height, NULL, NULL);
    }

    if (err == ESP_OK) {
        const config_roi_t *roi = &s_cfg.rois[index];
        img_affine_t map = view_map(&s_cfg, frame_width, frame_height);
        flow_roi_result_t res;
        err = read_roi(roi, rgb, frame_width, frame_height, &map, &res);
        if (err == ESP_OK) {
            *out_angle = res.raw;
            *out_confidence = res.confidence;
        }
    }
    camera_sensor_session_end(camera_linger_ms);
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t flow_controller_roi_preview(int index, bool resized, uint8_t **out_jpeg, size_t *out_len,
                                      uint32_t camera_linger_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = camera_sensor_session_begin();
    if (err != ESP_OK) {
        xSemaphoreGive(s_lock);
        return err;
    }
    config_store_load(&s_cfg);

    uint8_t *rgb = NULL;
    int frame_width, frame_height;
    if (index < 0 || index >= s_cfg.roi_count) {
        err = ESP_ERR_NOT_FOUND;
    } else {
        err = capture_rgb(&rgb, &frame_width, &frame_height, NULL, NULL);
    }

    if (err == ESP_OK) {
        const config_roi_t *roi = &s_cfg.rois[index];
        img_affine_t map = view_map(&s_cfg, frame_width, frame_height);
        model_slot_t *model = model_for(roi);

        if (resized && model->classifier != NULL) {
            // Streaming warp+resize: no native crop allocation.
            int mw, mh, mc;
            classifier_input_shape(model->classifier, &mw, &mh, &mc);
            uint8_t *small = malloc((size_t)mw * mh * 3);
            if (small == NULL ||
                !image_warp_resize(rgb, frame_width, frame_height, 3, &map, roi->rect.x, roi->rect.y,
                                   roi->rect.width, roi->rect.height, 255, small, mw, mh, NULL)) {
                ESP_LOGE(TAG, "no memory to warp-resize the %s preview crop", roi->name);
                err = ESP_ERR_NO_MEM;
            } else if (!encode_jpeg(small, mw, mh, out_jpeg, out_len)) {
                err = ESP_FAIL;
            }
            free(small);
        } else {
            int w = roi->rect.width;
            int h = roi->rect.height;
            uint8_t *crop = heap_caps_malloc((size_t)w * h * 3, MALLOC_CAP_SPIRAM);
            err = crop != NULL ? ESP_OK : ESP_ERR_NO_MEM;
            if (err == ESP_OK) {
                image_warp_bilinear(rgb, frame_width, frame_height, 3, &map, roi->rect.x, roi->rect.y, w, h, 255,
                                    crop);
                if (!encode_jpeg(crop, w, h, out_jpeg, out_len)) {
                    err = ESP_FAIL;
                }
            } else {
                ESP_LOGE(TAG, "no PSRAM for the %dx%d %s preview crop (%u free)", w, h, roi->name,
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            }
            heap_caps_free(crop);
        }
    }
    camera_sensor_session_end(camera_linger_ms);
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t flow_controller_sample_crops(bool resized, int type_filter, uint8_t **out_buf, size_t *out_len,
                                       uint32_t camera_linger_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = camera_sensor_session_begin();
    if (err != ESP_OK) {
        xSemaphoreGive(s_lock);
        return err;
    }
    config_store_load(&s_cfg);

    // The header carries the number of matching windows, so count them
    // (and size the bundle) before allocating.
    int match_count = 0;
    size_t capacity = 8, len = 0;
    for (int i = 0; i < s_cfg.roi_count; i++) {
        int t = s_cfg.rois[i].type == CONFIG_ROI_ANALOG ? 1 : 0;
        if (type_filter < 0 || type_filter == t) {
            match_count++;
            const config_roi_t *roi = &s_cfg.rois[i];
            size_t pixels = (size_t)roi->rect.width * (size_t)roi->rect.height * 3;
            if (resized) {
                model_slot_t *model = model_for(roi);
                if (model->classifier != NULL) {
                    int mw, mh, mc;
                    classifier_input_shape(model->classifier, &mw, &mh, &mc);
                    pixels = (size_t)mw * (size_t)mh * (size_t)mc;
                }
            }
            capacity += 8 + pixels;
        }
    }

    uint8_t *rgb = NULL;
    int frame_width, frame_height;
    if (match_count <= 0) {
        err = ESP_ERR_NOT_FOUND;
    } else {
        err = capture_rgb(&rgb, &frame_width, &frame_height, NULL, NULL);
    }

    // One frame is captured for all windows, so the bundle is one capture
    // rather than one per window. Pre-sized above: no realloc while a
    // crop is held.
    uint8_t *bundle = NULL;
    if (err == ESP_OK) {
        bundle = heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM);
        if (bundle == NULL) {
            err = ESP_ERR_NO_MEM;
        } else {
            memcpy(bundle, "SMP1", 4);
            bundle[4] = (uint8_t)match_count;
            bundle[5] = bundle[6] = bundle[7] = 0;
            len = 8;
        }
    }

    if (err == ESP_OK) {
        img_affine_t map = view_map(&s_cfg, frame_width, frame_height);

        for (int i = 0; err == ESP_OK && i < s_cfg.roi_count; i++) {
            const config_roi_t *roi = &s_cfg.rois[i];
            int t = roi->type == CONFIG_ROI_ANALOG ? 1 : 0;
            if (type_filter >= 0 && type_filter != t) {
                continue;
            }

            uint8_t *img = NULL;
            uint8_t *small = NULL;
            uint8_t *crop = NULL;
            int w = roi->rect.width;
            int h = roi->rect.height;
            int channels = 3;
            model_slot_t *model = model_for(roi);
            if (resized && model->classifier != NULL) {
                int mc;
                classifier_input_shape(model->classifier, &w, &h, &mc);
                channels = mc;
                small = malloc((size_t)w * h * 3);
                bool outside = false;
                if (small == NULL ||
                    !image_warp_resize(rgb, frame_width, frame_height, 3, &map, roi->rect.x, roi->rect.y,
                                       roi->rect.width, roi->rect.height, 255, small, w, h, &outside)) {
                    free(small);
                    err = ESP_ERR_NO_MEM;
                    break;
                }
                if (outside) {
                    free(small);
                    err = ESP_ERR_INVALID_SIZE;
                    break;
                }
                img = small;
                if (mc == 1) {
                    image_rgb888_to_gray8(img, w, h, img);
                }
            } else {
                crop = heap_caps_malloc((size_t)w * h * 3, MALLOC_CAP_SPIRAM);
                if (crop == NULL) {
                    err = ESP_ERR_NO_MEM;
                    break;
                }
                if (image_warp_bilinear(rgb, frame_width, frame_height, 3, &map, roi->rect.x, roi->rect.y, w, h,
                                        255, crop) > 0) {
                    heap_caps_free(crop);
                    err = ESP_ERR_INVALID_SIZE;
                    break;
                }
                img = crop;
            }

            size_t pixels = (size_t)w * h * (size_t)channels;
            if (len + 8 + pixels > capacity) {
                free(small);
                heap_caps_free(crop);
                err = ESP_ERR_NO_MEM;
                break;
            }
            bundle[len++] = (uint8_t)i;
            bundle[len++] = roi->type == CONFIG_ROI_ANALOG ? 1 : 0;
            bundle[len++] = (uint8_t)(w & 0xff);
            bundle[len++] = (uint8_t)(w >> 8);
            bundle[len++] = (uint8_t)(h & 0xff);
            bundle[len++] = (uint8_t)(h >> 8);
            bundle[len++] = (uint8_t)channels;
            bundle[len++] = 0;
            memcpy(bundle + len, img, pixels);
            len += pixels;
            free(small);
            heap_caps_free(crop);
            vTaskDelay(1);
        }
    }

    camera_sensor_session_end(camera_linger_ms);
    xSemaphoreGive(s_lock);

    if (err != ESP_OK) {
        free(bundle);
        return err;
    }
    *out_buf = bundle;
    *out_len = len;
    return ESP_OK;
}
