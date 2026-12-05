#pragma once

#include <stdbool.h>

#include "esp_err.h"

// The SoC's internal temperature sensor can be installed once per boot,
// so it has one owner here instead of one per consumer (the info page and
// the Home Assistant diagnostic entity both read it).
esp_err_t cpu_temp_init(void);

// False when the sensor isn't available (init failed or never ran).
bool cpu_temp_read(float *celsius);
