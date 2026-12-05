#include "cpu_temp.h"

#include <stddef.h>

#include "driver/temperature_sensor.h"

static temperature_sensor_handle_t s_sensor;
static bool s_init_done;

esp_err_t cpu_temp_init(void)
{
    if (s_init_done) {
        return s_sensor != NULL ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
    }
    s_init_done = true;

    // Same range as the info page always used; readings outside it clip
    // but never fail.
    temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 50);
    if (temperature_sensor_install(&config, &s_sensor) != ESP_OK ||
        temperature_sensor_enable(s_sensor) != ESP_OK) {
        s_sensor = NULL;
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

bool cpu_temp_read(float *celsius)
{
    return s_sensor != NULL && celsius != NULL && temperature_sensor_get_celsius(s_sensor, celsius) == ESP_OK;
}
