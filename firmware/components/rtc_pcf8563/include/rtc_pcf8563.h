#pragma once

#include <stdbool.h>
#include <time.h>

#include "esp_err.h"

// Probes for a PCF8563 RTC on the board's I2C bus (see board.h). This
// hardware is entirely optional -- most installs run on SNTP alone;
// this exists for offline/basement sites with no route to an NTP
// server, so the device still has a roughly-correct clock across
// reboots. Returns ESP_ERR_NOT_FOUND if nothing responds at its
// address, which is a normal, expected outcome, not a failure worth
// logging loudly about.
esp_err_t rtc_pcf8563_init(void);
bool rtc_pcf8563_is_present(void);

// Time is UTC by convention, matching how this project treats system
// time throughout (see time_sync). get_time() fails with
// ESP_ERR_INVALID_RESPONSE if the chip's own low-voltage (VL) flag is
// set -- it lost backup power since it was last set, so its time isn't
// trustworthy. Ignores the chip's century bit (assumes 20xx); this
// device won't be running in 2100.
esp_err_t rtc_pcf8563_get_time(struct tm *out);
esp_err_t rtc_pcf8563_set_time(const struct tm *tm);
