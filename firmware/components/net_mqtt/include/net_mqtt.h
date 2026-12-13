#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "config_codec.h"

// Publishes the flat topic scheme (and Home Assistant discovery) under
// the configured device name (cfg's effective name, "watermeter" by
// default): values live in one topic each under "<device_name>/", keyed
// by unique_id "<device_name>-<metric>". With the default name an
// existing HA installation keeps its `watermeter` device and its 17
// entities; a second meter sets its own name and becomes its own HA
// device. `device_id` is only the MQTT client ID (and the source of
// the topics the old scheme left behind).
//
// Call once, after STA WiFi is up, when cfg->enabled.
// `read_interval_ms` is published as the `interval` entity (minutes).
esp_err_t net_mqtt_init(const config_mqtt_t *cfg, const char *device_id, uint32_t read_interval_ms);

// One reading, published to every reading topic plus the device metrics
// (uptime, heap, RSSI, temperature, ...), all retained.
typedef struct {
    // What Home Assistant shows in `value`; NAN when this round composed
    // no reading (a mid-roll digit, a failed read), in which case the last
    // accepted value stays published.
    double value;
    int decimals;
    // The read with a mid-roll "N" still in it, e.g. "11N.432".
    const char *raw_text;
    // "no error" or why this read was rejected.
    const char *error;
    // The post-processing gates took this as a new accepted reading, so it
    // moves the baseline that `changeabsolut` and the rates are computed
    // against. A rejected read republishes the previous value instead.
    bool accepted;
} net_mqtt_reading_t;

// No-op (returns ESP_OK) if the client isn't connected yet -- a transient
// MQTT drop isn't a read failure. The call never waits on the network:
// messages go into the MQTT task's outbox.
esp_err_t net_mqtt_publish_reading(const net_mqtt_reading_t *reading);
