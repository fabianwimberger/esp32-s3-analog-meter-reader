#pragma once

#include "esp_err.h"

// Improv Serial over the USB-Serial/JTAG port: the web installer, or
// tools/provision.py, sends WiFi credentials right after flashing. They
// are tested before they are saved; on success the device reports its
// URL and restarts into normal mode. Also answers state, device info and
// network scan requests. Call once, after the WiFi stack has started.
esp_err_t improv_start(const char *device_name);
