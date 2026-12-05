#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_camera.h"
#include "esp_err.h"

// The OV3660 is the only supported sensor: it is the only esp32-camera
// driver built (see sdkconfig.defaults), so any other sensor fails init.

// Probes the sensor once (init, detect by SCCB product ID, power down
// again). Call once at boot.
esp_err_t camera_sensor_init(void);

// Name/model/max resolution as reported by esp32-camera's own sensor
// table. NULL if no supported sensor was detected.
const camera_sensor_info_t *camera_sensor_get_info(void);

// Auto-exposure/auto-gain state as read from the sensor at the end of
// the most recent session (invalid until the first one). `exposure_rows`
// and `vts_rows` are in sensor row time: exposure close to vts means AEC
// spent the frame integrating rather than reaching for `gain_x` (in x,
// e.g. 1.0 = no gain). Read-only, no camera needed to query.
typedef struct {
    bool valid;
    uint32_t exposure_rows;
    uint32_t vts_rows;
    float gain_x;
    bool night_mode;
} camera_exposure_t;

const camera_exposure_t *camera_sensor_get_exposure(void);

// The camera is powered only while at least one session is open. The
// first session powers it up with the illumination LEDs on and waits
// for auto exposure to settle (~4s); later sessions reuse it. When the
// last one ends, the camera and LEDs go dark after `linger_ms`, or
// immediately for 0 -- interactive setup lingers so consecutive clicks
// don't each pay the wake-up, the periodic read doesn't.
esp_err_t camera_sensor_session_begin(void);
void camera_sensor_session_end(uint32_t linger_ms);

// Captures one JPEG frame; needs an open session. Returns NULL on
// failure. Release the frame with camera_sensor_release().
camera_fb_t *camera_sensor_capture(void);
void camera_sensor_release(camera_fb_t *fb);

// Powers the camera down now (no-op while a session is open) so the next
// wake-up picks up a changed zoom window.
void camera_sensor_restart(void);
