#include "camera_sensor.h"

#include "board.h"
#include "config_store.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "illumination.h"

static const char *TAG = "camera_sensor";

// OV3660 full array (AI-on-the-edge-device uses these as the set_res_raw "total").
#define SENSOR_FULL_W 2048
#define SENSOR_FULL_H 1536

// Auto exposure/white balance need this long after power-up (and with
// the LEDs freshly on) before frames are usable. Longer than
// AI-on-the-edge-device's 2s WaitBeforeTakingPicture because night mode
// below lets a single integration run to hundreds of ms, so several
// frames are needed for AEC to converge.
#define SETTLE_MS 4000

// OV3660 rows per frame at the longest exposure (also the night-mode
// ceiling). Written to VTS (0x380e/0x380f), which is both the frame
// period and auto-exposure's per-frame maximum: raising it is what lets
// AEC integrate for hundreds of ms instead of jumping to gain, so a
// static meter can spend time rather than noise. The driver's frame
// wait is 4s, so this stays far inside it. Set 0 to leave the default.
#define OV3660_NIGHT_MAX_ROWS 12000

#define FB_COUNT 2
// Oldest frame a capture accepts. Continuous polling (live view) never
// exceeds it; a frame left over from an idle linger does.
#define MAX_FRAME_AGE_US (2 * 1000 * 1000)

static const camera_sensor_info_t *s_info;

// Last AEC/AGC state seen while the camera was powered (see the getter
// in the header). Read at the end of a session's settle.
static camera_exposure_t s_exposure;

static uint32_t read_reg_or(sensor_t *sensor, int reg)
{
    int v = sensor->get_reg(sensor, reg, 0xff);
    return v < 0 ? 0 : (uint32_t)v;
}

static void read_exposure(sensor_t *sensor)
{
    if (sensor == NULL || sensor->get_reg == NULL) {
        return;
    }
    // Same layout esp32-camera's get_aec_value/get_agc_gain decode.
    uint32_t r0 = read_reg_or(sensor, 0x3500);
    uint32_t r1 = read_reg_or(sensor, 0x3501);
    uint32_t r2 = read_reg_or(sensor, 0x3502);
    uint32_t g0 = read_reg_or(sensor, 0x350a);
    uint32_t g1 = read_reg_or(sensor, 0x350b);
    s_exposure.exposure_rows = ((r0 & 0x0f) << 12) | ((r1 & 0xff) << 4) | ((r2 & 0xf0) >> 4);
    s_exposure.gain_x = (float)(((g0 & 0x03) << 8) | (g1 & 0xff)) / 16.0f;
    s_exposure.vts_rows = (read_reg_or(sensor, 0x380e) << 8) | read_reg_or(sensor, 0x380f);
    s_exposure.night_mode = read_reg_or(sensor, 0x3a00) & 0x04;
    s_exposure.valid = true;
    ESP_LOGI(TAG, "AE: %u/%u rows, gain %.2fx, night=%d", (unsigned)s_exposure.exposure_rows,
             (unsigned)s_exposure.vts_rows, s_exposure.gain_x, s_exposure.night_mode);
}

const camera_exposure_t *camera_sensor_get_exposure(void)
{
    return &s_exposure;
}

// Guards the power state below. Held across power-up and settling, so a
// second session waits for the first one's wake-up instead of repeating it.
static SemaphoreHandle_t s_lock;
static int s_sessions;
static bool s_powered;
// Set by camera_sensor_restart(): the next time the last session ends,
// power down immediately instead of lingering, so a config change (zoom)
// is picked up on the following wake.
static bool s_force_off;
static int64_t s_keep_until_us;
static esp_timer_handle_t s_off_timer;

static esp_err_t power_up(bool light)
{
    // Driver zoom: pick the framesize that is the zoom window, then crop
    // the sensor to a centered window of exactly that size (jomjol's
    // recipe). The output equals the window, so no upscaling is needed and
    // the DMA stays matched to the framesize. 4:3 sizes only.
    // Static: config_t grew with per-ROI scale points, and the boot-time
    // probe below runs this on the 3.5KB main-task stack. Callers hold
    // s_lock (or are single-threaded at boot), so sharing is safe.
    static config_t cfg;
    config_store_load(&cfg);
    framesize_t frame_size = FRAMESIZE_UXGA;
    int win_w = 0; // 0 = no crop (full framesize, standard scaling)
    int win_h = 0;
    if (cfg.zoom >= 6.0f) {
        frame_size = FRAMESIZE_QVGA;
        win_w = 320;
        win_h = 240;
    } else if (cfg.zoom >= 3.0f) {
        frame_size = FRAMESIZE_VGA;
        win_w = 640;
        win_h = 480;
    } else if (cfg.zoom >= 2.4f) {
        frame_size = FRAMESIZE_SVGA;
        win_w = 800;
        win_h = 600;
    } else if (cfg.zoom >= 1.7f) {
        frame_size = FRAMESIZE_XGA;
        win_w = 1024;
        win_h = 768;
    } else if (cfg.zoom >= 1.2f) {
        // Native 1600x1200 crop of the 2048x1536 array: a lossless 1.28x
        // zoom (no ISP scaling, unlike the full-frame UXGA downscale).
        frame_size = FRAMESIZE_UXGA;
        win_w = 1600;
        win_h = 1200;
    }

    camera_config_t config = {
        .pin_pwdn = BOARD_CAM_PWDN_GPIO,
        .pin_reset = BOARD_CAM_RESET_GPIO,
        .pin_xclk = BOARD_CAM_XCLK_GPIO,
        .pin_sccb_sda = BOARD_CAM_SIOD_GPIO,
        .pin_sccb_scl = BOARD_CAM_SIOC_GPIO,
        .pin_d7 = BOARD_CAM_Y9_GPIO,
        .pin_d6 = BOARD_CAM_Y8_GPIO,
        .pin_d5 = BOARD_CAM_Y7_GPIO,
        .pin_d4 = BOARD_CAM_Y6_GPIO,
        .pin_d3 = BOARD_CAM_Y5_GPIO,
        .pin_d2 = BOARD_CAM_Y4_GPIO,
        .pin_d1 = BOARD_CAM_Y3_GPIO,
        .pin_d0 = BOARD_CAM_Y2_GPIO,
        .pin_vsync = BOARD_CAM_VSYNC_GPIO,
        .pin_href = BOARD_CAM_HREF_GPIO,
        .pin_pclk = BOARD_CAM_PCLK_GPIO,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_JPEG,
        // UXGA 1600x1200 by default (the largest the full-frame RGB888
        // decode fits with PSRAM headroom); the driver zoom swaps in a
        // smaller 4:3 framesize.
        .frame_size = frame_size,
        .jpeg_quality = 12,
        .fb_count = FB_COUNT,
        .fb_location = CAMERA_FB_IN_PSRAM,
        // Capture only when a buffer is free: with GRAB_LATEST the sensor
        // runs flat out (~25 fps) and drops frames we never consume -- the
        // live view wants 3 fps, so that is only heat and FB-OVF spam.
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };

    if (light) {
        illumination_set(true);
    }
    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        illumination_set(false);
        ESP_LOGE(TAG, "esp_camera_init failed: %s", esp_err_to_name(err));
        return err;
    }

    sensor_t *sensor = esp_camera_sensor_get();
    s_info = esp_camera_sensor_get_info(&sensor->id);

    if (win_w > 0 && win_h > 0) {
        // The window can be panned: 0..1 across the full array (0.5 centred).
        int max_x = SENSOR_FULL_W - win_w;
        int max_y = SENSOR_FULL_H - win_h;
        int xo = ((int)(cfg.zoom_x * max_x)) & ~7;
        int yo = ((int)(cfg.zoom_y * max_y)) & ~7;
        if (xo > max_x) xo = max_x & ~7;
        if (yo > max_y) yo = max_y & ~7;
        int ret = sensor->set_res_raw(sensor, xo, yo, xo + win_w, yo + win_h, 0, 0, SENSOR_FULL_W, SENSOR_FULL_H,
                                      win_w, win_h, false, false);
        if (ret == 0) {
            ESP_LOGI(TAG, "driver zoom %.2fx -> %dx%d window at %d,%d", cfg.zoom, win_w, win_h, xo, yo);
        } else {
            ESP_LOGW(TAG, "driver zoom window rejected, using the full frame");
        }
    }

    // Low-light tuning: auto-exposure stays in charge of brightness, but
    // night mode lets it integrate past one frame so this static meter
    // can trade time for analog gain (the grain). AEC reaches for
    // integration before gain, so bright light still gets a short
    // exposure and this never overexposes.
    sensor->set_aec2(sensor, 1);
    if (OV3660_NIGHT_MAX_ROWS > 0) {
        int hi = (OV3660_NIGHT_MAX_ROWS >> 8) & 0xff;
        int lo = OV3660_NIGHT_MAX_ROWS & 0xff;
        // Night-mode frame ceiling: {0x3a02,0x3a03} is the 60 Hz pair,
        // {0x3a14,0x3a15} the 50 Hz one.
        sensor->set_reg(sensor, 0x3a02, 0xff, hi);
        sensor->set_reg(sensor, 0x3a03, 0xff, lo);
        sensor->set_reg(sensor, 0x3a14, 0xff, hi);
        sensor->set_reg(sensor, 0x3a15, 0xff, lo);
        // VTS, i.e. the longest a single frame may integrate. Night mode
        // alone does not lower the frame rate on this sensor, so without
        // this AEC still tops out at one 1564-row frame and reaches for
        // gain right after.
        sensor->set_reg(sensor, 0x380e, 0xff, hi);
        sensor->set_reg(sensor, 0x380f, 0xff, lo);
    }
    ESP_LOGI(TAG, "long exposure: %d rows/frame", OV3660_NIGHT_MAX_ROWS);

    // Light touch: with the gain capped there is little noise to hide,
    // and heavy denoise is what smears fine digit strokes.
    sensor->set_denoise(sensor, 2);
    s_force_off = false;
    return ESP_OK;
}

static void power_down(void)
{
    esp_camera_deinit();
    illumination_set(false);
    s_powered = false;
}

// Frames keep streaming into the driver's buffers while this runs, so
// auto exposure converges; the last one is what the first capture gets.
static void settle(void)
{
    int64_t until = esp_timer_get_time() + (int64_t)SETTLE_MS * 1000;
    while (esp_timer_get_time() < until) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == NULL) {
            break;
        }
        esp_camera_fb_return(fb);
    }
}

static void off_timer_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_sessions == 0 && s_powered && esp_timer_get_time() >= s_keep_until_us) {
        power_down();
    }
    xSemaphoreGive(s_lock);
}

esp_err_t camera_sensor_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    esp_timer_create_args_t timer_args = { .callback = off_timer_cb, .name = "camera_off" };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_off_timer));

    esp_err_t err = power_up(false);
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "detected sensor %s -- powered down until needed", s_info ? s_info->name : "unknown");
    esp_camera_deinit();
    return ESP_OK;
}

const camera_sensor_info_t *camera_sensor_get_info(void)
{
    return s_info;
}

esp_err_t camera_sensor_session_begin(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_timer_stop(s_off_timer);
    esp_err_t err = ESP_OK;
    if (!s_powered) {
        err = power_up(true);
        if (err == ESP_OK) {
            s_powered = true;
            settle();
        }
    }
    if (err == ESP_OK) {
        read_exposure(esp_camera_sensor_get());
        s_sessions++;
    }
    xSemaphoreGive(s_lock);
    return err;
}

void camera_sensor_session_end(uint32_t linger_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int64_t now = esp_timer_get_time();
    int64_t keep = now + (int64_t)linger_ms * 1000;
    if (keep > s_keep_until_us) {
        s_keep_until_us = keep;
    }
    if (s_sessions > 0 && --s_sessions == 0 && s_powered) {
        if (s_force_off || s_keep_until_us <= now) {
            s_force_off = false;
            power_down();
        } else {
            esp_timer_start_once(s_off_timer, (uint64_t)(s_keep_until_us - now));
        }
    }
    xSemaphoreGive(s_lock);
}

// With CAMERA_GRAB_WHEN_EMPTY the driver fills its buffers once and then
// waits, so a lingering camera would hand out the frame shot right after
// the previous capture, up to the linger time old. Such frames are
// dropped until a recent one arrives.
camera_fb_t *camera_sensor_capture(void)
{
    int64_t requested_us = esp_timer_get_time();
    for (int i = 0; i < FB_COUNT; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == NULL) {
            return NULL;
        }
        int64_t shot_us = (int64_t)fb->timestamp.tv_sec * 1000000 + fb->timestamp.tv_usec;
        if (requested_us - shot_us <= MAX_FRAME_AGE_US) {
            return fb;
        }
        esp_camera_fb_return(fb);
    }
    return esp_camera_fb_get();
}

// Powers the camera down now (no-op while a session is open) so the next
// wake-up re-reads the config, e.g. after the zoom changed.
void camera_sensor_restart(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_force_off = true;
    if (s_sessions == 0 && s_powered) {
        s_force_off = false;
        power_down();
    }
    xSemaphoreGive(s_lock);
}

void camera_sensor_release(camera_fb_t *fb)
{
    esp_camera_fb_return(fb);
}
