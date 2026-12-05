#include "config_store.h"

#include <stdlib.h>

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "config_store";

#define NVS_NAMESPACE "meter_cfg"
// The config JSON is an NVS blob, not a string: strings are capped at 4000
// bytes, which a fully populated config with per-window places now exceeds.
#define NVS_KEY_CONFIG "config"
// Older builds stored the same JSON as an NVS string; read once and migrated.
#define NVS_KEY_CONFIG_LEGACY "config_json"
#define NVS_KEY_PREVALUE "prevalue"

// Same layout as the NVS blob, so the two fields can't drift.
typedef struct {
    double value;
    int64_t timestamp;
} prevalue_t;

static void erase_legacy_config(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (nvs_erase_key(handle, NVS_KEY_CONFIG_LEGACY) == ESP_OK) {
        nvs_commit(handle);
    }
    nvs_close(handle);
}

esp_err_t config_store_load(config_t *out)
{
    // Defaults first, so callers that ignore an NVS error (auth checks,
    // handlers) never act on an uninitialized struct.
    config_set_defaults(out);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    size_t len = 0;
    err = nvs_get_blob(handle, NVS_KEY_CONFIG, NULL, &len);
    if (err == ESP_OK && len > 0) {
        char *json = malloc(len + 1);
        if (json == NULL) {
            nvs_close(handle);
            return ESP_ERR_NO_MEM;
        }
        size_t read = len;
        err = nvs_get_blob(handle, NVS_KEY_CONFIG, json, &read);
        nvs_close(handle);
        if (err == ESP_OK) {
            json[read] = '\0';
            if (!config_decode_json(json, out)) {
                ESP_LOGW(TAG, "stored config is not valid JSON, using defaults");
                config_set_defaults(out);
            }
        }
        free(json);
        return err;
    }

    // Migrate the old NVS-string config to the blob key.
    len = 0;
    err = nvs_get_str(handle, NVS_KEY_CONFIG_LEGACY, NULL, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        nvs_close(handle);
        return err;
    }
    char *json = malloc(len);
    if (json == NULL) {
        nvs_close(handle);
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_str(handle, NVS_KEY_CONFIG_LEGACY, json, &len);
    nvs_close(handle);
    if (err == ESP_OK) {
        if (!config_decode_json(json, out)) {
            ESP_LOGW(TAG, "stored config is not valid JSON, using defaults");
            config_set_defaults(out);
        } else if (config_store_save(out) == ESP_OK) {
            erase_legacy_config();
            ESP_LOGI(TAG, "migrated the config from the old NVS string to a blob");
        }
    }
    free(json);
    return err;
}

esp_err_t config_store_save(const config_t *cfg)
{
    // Grows on demand: the config no longer has to fit a fixed NVS string
    // limit, so the buffer follows the encoded size instead.
    size_t cap = 4096;
    char *buf = NULL;
    size_t len = 0;
    while (buf == NULL) {
        buf = malloc(cap);
        if (buf == NULL) {
            return ESP_ERR_NO_MEM;
        }
        len = config_encode_json(cfg, buf, cap);
        if (len == 0) {
            free(buf);
            buf = NULL;
            if (cap >= 65536) {
                return ESP_ERR_INVALID_SIZE;
            }
            cap *= 2;
        }
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        free(buf);
        return err;
    }

    err = nvs_set_blob(handle, NVS_KEY_CONFIG, buf, len);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    free(buf);
    return err;
}

esp_err_t config_store_save_prevalue(double value, int64_t timestamp)
{
    prevalue_t stored = { .value = value, .timestamp = timestamp };

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, NVS_KEY_PREVALUE, &stored, sizeof(stored));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t config_store_load_prevalue(double *value, int64_t *timestamp)
{
    prevalue_t stored;
    size_t len = sizeof(stored);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_get_blob(handle, NVS_KEY_PREVALUE, &stored, &len);
    nvs_close(handle);
    if (err == ESP_OK && len != sizeof(stored)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        *value = stored.value;
        *timestamp = stored.timestamp;
    }
    return err;
}

esp_err_t config_store_clear_prevalue(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_key(handle, NVS_KEY_PREVALUE);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}
