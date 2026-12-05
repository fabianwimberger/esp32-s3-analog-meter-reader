#pragma once

#include <stdbool.h>

#include "esp_err.h"

// Starts the HTTP server in "setup" mode: only the WiFi + admin-password
// form (POST /setup), served on the SoftAP. Open on first boot; once an
// admin password exists (the fallback AP after WiFi failed) it requires
// that password and only replaces the WiFi credentials.
esp_err_t web_ui_start_setup(void);

// Starts the full HTTP server -- capture/info/classify plus the
// alignment/ROI setup pages -- all protected by HTTP Basic Auth against
// the admin password set during initial setup. Call once STA WiFi is
// connected.
esp_err_t web_ui_start(void);

// Maintenance mode (RAM-only flag, lost on reboot): while set,
// GET /classify answers 503 and main's periodic read task idles, so
// POST /model/update can rewrite the models partition without
// inference running concurrently. Model upload requires it.
void web_ui_set_maintenance(bool enabled);
bool web_ui_in_maintenance(void);
