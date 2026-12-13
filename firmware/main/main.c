#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "board.h"
#include "camera_sensor.h"
#include "config_store.h"
#include "cpu_temp.h"
#include "flow_controller.h"
#include "illumination.h"
#include "improv.h"
#include "net_mqtt.h"
#include "net_tftp.h"
#include "time_sync.h"
#include "net_wifi.h"
#include "web_ui.h"

static const char *TAG = "esp32-s3-meter";

// Fixed autonomous read cadence (not user-configurable).
#define METER_READ_INTERVAL_MS (60 * 1000)

// How long STA is retried at boot before falling back to the setup AP.
#define STA_CONNECT_WINDOW_MS (2 * 60 * 1000)

// The fallback setup AP restarts (retrying STA) after this long with no
// client connected: a router that came back late, e.g. booting slower
// than the meter after a power cut, must not strand it in AP mode.
#define FALLBACK_AP_IDLE_MS (5 * 60 * 1000)

// net_tftp_upload alone keeps two ~1.5KB packet buffers on the stack,
// on top of the read pipeline and float logging.
#define METER_READ_STACK_SIZE 8192

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

// One stable device identity for SoftAP SSID, MQTT client ID and HA discovery.
static void device_id(char *out, size_t out_len)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, out_len, "esp32-s3-meter-%02x%02x", mac[4], mac[5]);
}

static config_tftp_t s_tftp_cfg;
static char s_device_id[32];
// Per-file sequence, randomly seeded per boot: timestamps alone don't
// separate two uploads in the same second, or any uploads before SNTP
// syncs (all stamped epoch). Random start also separates boots.
static uint32_t s_upload_seq;

// Uploads one image of a read to the TFTP server. Best effort: failures
// only log, never fail the read itself.
static void tftp_push_one(const char *label, const char *kind, const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return;
    }
    time_t now = time(NULL);
    char path[192];
    uint32_t seq = s_upload_seq++;
    // The label first, the way the meter this replaces named its log crops, so
    // the crop carries what it was read as: the training pipelines parse the
    // leading token, and a crop whose reading is lost is worth nothing later.
    char name[64];
    if (label != NULL) {
        snprintf(name, sizeof(name), "%s_%s_%s_%lld_%lu", label, kind, s_device_id, (long long)now,
                 (unsigned long)seq);
    } else {
        snprintf(name, sizeof(name), "%s_%lld_%lu_%s", s_device_id, (long long)now, (unsigned long)seq,
                 kind);
    }
    if (s_tftp_cfg.remote_dir[0] != '\0') {
        snprintf(path, sizeof(path), "%s/%s.jpg", s_tftp_cfg.remote_dir, name);
    } else {
        snprintf(path, sizeof(path), "%s.jpg", name);
    }
    if (net_tftp_upload(&s_tftp_cfg, path, data, len) != ESP_OK) {
        ESP_LOGW(TAG, "TFTP upload of %s failed", path);
    }
}

// Full frame plus every ROI crop, the crops named after their ROI.
static void tftp_push_reading(const flow_result_t *result, const flow_images_t *images)
{
    if (!s_tftp_cfg.enabled) {
        return;
    }
    // Reloaded per read: ROIs are edited at runtime without a restart.
    // Static: the config is ~1.6KB.
    static config_t cfg;
    config_store_load(&cfg);

    tftp_push_one(NULL, "full", images->full_jpeg, images->full_jpeg_len);
    for (int i = 0; i < images->roi_count; i++) {
        char kind[CONFIG_ROI_NAME_LEN + 8];
        if (i < cfg.roi_count && cfg.rois[i].name[0] != '\0') {
            snprintf(kind, sizeof(kind), "%s", cfg.rois[i].name);
        } else {
            snprintf(kind, sizeof(kind), "roi%d", i + 1);
        }
        char label[16];
        const flow_roi_result_t *roi = &result->rois[i];
        if (roi->type == CLASSIFIER_TYPE_DIAL) {
            snprintf(label, sizeof(label), "%.1f", roi->value);
        } else if (isnan(roi->value)) {
            strlcpy(label, "N", sizeof(label));
        } else {
            snprintf(label, sizeof(label), "%d", (int)(roi->value + 0.5f));
        }
        tftp_push_one(label, kind, images->roi_jpeg[i], images->roi_jpeg_len[i]);
    }
}

static void meter_read_task(void *arg)
{
    (void)arg;
    TickType_t next_read = xTaskGetTickCount();
    while (1) {
        if (web_ui_in_maintenance()) {
            // Model upload in progress (or armed): no reads, no uploads.
            vTaskDelay(pdMS_TO_TICKS(10000));
            next_read = xTaskGetTickCount();
            continue;
        }
        flow_result_t result;
        flow_images_t images = { 0 };
        // Skip full-frame copy and per-ROI JPEG encoding when TFTP is off
        // (standalone MQTT-only mode): flow_controller still caches the raw
        // camera JPEG for the Overview page.
        esp_err_t read_err = flow_controller_run_once(&result, s_tftp_cfg.enabled ? &images : NULL, 0);
        if (read_err == ESP_OK) {
            // Published alongside every reading: what happened (N filled,
            // rollover, rate), also shown by the HA diagnostic Status entity.
            meter_postprocess_report_t report = {
                .value_valid = result.value_valid,
                .n_filled = result.n_filled,
                .rollover_adjusted = result.rollover_adjusted,
                .status = result.postprocess_status,
                .raw_text = result.raw_text,
                .reported_value = result.value,
            };
            char error[160];
            meter_postprocess_status_text(&report, error, sizeof(error));
            if (strcmp(error, "no error") != 0) {
                ESP_LOGI(TAG, "%s", error);
            }
            net_mqtt_reading_t reading = {
                .value = result.value_valid ? result.value : NAN,
                .decimals = result.precision,
                .raw_text = result.raw_text,
                .error = error,
                .accepted = result.reading_accepted,
            };
            net_mqtt_publish_reading(&reading);
            if (s_tftp_cfg.enabled) {
                tftp_push_reading(&result, &images);
                flow_images_free(&images);
            }
        } else {
            ESP_LOGW(TAG, "periodic read failed: %s", esp_err_to_name(read_err));
            net_mqtt_reading_t reading = {
                .value = NAN,
                .error = "Read failed - see log",
            };
            net_mqtt_publish_reading(&reading);
        }
        // Paced from each read's start: a read with camera wake-up and
        // uploads takes several seconds and must not stretch the cadence.
        xTaskDelayUntil(&next_read, pdMS_TO_TICKS(METER_READ_INTERVAL_MS));
    }
}

void app_main(void)
{
    board_led_init();
    ESP_LOGI(TAG, "esp32-s3-meter starting");

    init_nvs();
    // Static: ~1.6KB, and the main task's stack is small.
    static config_t cfg;
    config_store_load(&cfg);

    illumination_init();
    // Installed once for both the info page and the HA diagnostic entity;
    // not fatal, the sensor is optional.
    if (cpu_temp_init() != ESP_OK) {
        ESP_LOGW(TAG, "CPU temperature sensor unavailable");
    }
    // Not fatal: without a camera the web UI still comes up and /info
    // shows the missing sensor, instead of an opaque boot loop.
    if (camera_sensor_init() != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed -- needs the OV3660, check the ribbon; continuing without captures");
    }
    ESP_ERROR_CHECK(flow_controller_init());

    char id[32];
    device_id(id, sizeof(id));
    s_tftp_cfg = cfg.tftp;
    strncpy(s_device_id, id, sizeof(s_device_id) - 1);
    s_upload_seq = esp_random();
    // DHCP/DNS name follows the MQTT identity ("watermeter" by default),
    // before the first STA start carries it.
    net_wifi_set_hostname(config_mqtt_effective_name(&cfg.mqtt));

    bool configured = cfg.wifi.ssid[0] != '\0';
    if (configured) {
        ESP_ERROR_CHECK(net_wifi_start_sta(cfg.wifi.ssid, cfg.wifi.password));
    } else {
        ESP_ERROR_CHECK(net_wifi_start_ap(id));
    }
    // Started before the STA wait, so the web installer can hand over new
    // credentials in any mode. Not fatal: the setup AP still works.
    if (improv_start(id) != ESP_OK) {
        ESP_LOGW(TAG, "Improv serial unavailable");
    }

    bool fallback_ap = false;
    if (!configured) {
        ESP_ERROR_CHECK(web_ui_start_setup());
    } else if (net_wifi_wait_connected(STA_CONNECT_WINDOW_MS)) {
        time_sync_start();

        ESP_ERROR_CHECK(web_ui_start());

        if (cfg.mqtt.enabled && net_mqtt_init(&cfg.mqtt, id, METER_READ_INTERVAL_MS) != ESP_OK) {
            ESP_LOGE(TAG, "MQTT init failed");
        }
        if (cfg.mqtt.enabled || cfg.tftp.enabled) {
            // APP CPU (core 1): inference + upload are the long blocking
            // stages, so keep them off the PRO CPU where WiFi/LwIP live.
            xTaskCreatePinnedToCore(meter_read_task, "meter_read", METER_READ_STACK_SIZE, NULL, 5, NULL, 1);
        }
    } else {
        ESP_LOGW(TAG, "no WiFi for 2min -- opening setup AP to fix credentials");
        ESP_ERROR_CHECK(net_wifi_start_ap(id));
        ESP_ERROR_CHECK(web_ui_start_setup());
        fallback_ap = true;
    }

    // A freshly OTA'd image boots in PENDING_VERIFY. The web UI is up, so
    // confirm it and cancel the automatic rollback; a serial flash has no
    // pending state, so this is a no-op then.
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    if (running != NULL && esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
        ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
        ESP_LOGI(TAG, "OTA image marked valid, rollback cancelled");
    }

    ESP_LOGI(TAG, "free heap: %u internal, %u PSRAM",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    bool led_on = false;
    uint32_t ap_idle_ms = 0;
    while (1) {
        led_on = !led_on;
        board_led_set(led_on);
        vTaskDelay(pdMS_TO_TICKS(1000));

        if (fallback_ap) {
            ap_idle_ms = net_wifi_ap_station_count() > 0 ? 0 : ap_idle_ms + 1000;
            if (ap_idle_ms >= FALLBACK_AP_IDLE_MS) {
                ESP_LOGW(TAG, "setup AP unused for 5min -- restarting to retry WiFi");
                esp_restart();
            }
        }
    }
}
