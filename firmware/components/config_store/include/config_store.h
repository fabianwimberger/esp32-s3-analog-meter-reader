#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "config_codec.h"

// Loads config from NVS into `out`. If none is stored yet (fresh
// device), fills `out` via config_set_defaults() and returns ESP_OK --
// "nothing saved yet" isn't an error condition callers need to
// special-case.
esp_err_t config_store_load(config_t *out);

// Serializes `cfg` and writes it to NVS.
esp_err_t config_store_save(const config_t *cfg);

// The last accepted reading (see meter_postprocess), one value + Unix
// timestamp. Written only when the value changes, not once per read.
esp_err_t config_store_save_prevalue(double value, int64_t timestamp);
// ESP_ERR_NVS_NOT_FOUND when nothing has been stored yet.
esp_err_t config_store_load_prevalue(double *value, int64_t *timestamp);
// Forgets the stored reading, e.g. after the windows were reconfigured.
esp_err_t config_store_clear_prevalue(void);
