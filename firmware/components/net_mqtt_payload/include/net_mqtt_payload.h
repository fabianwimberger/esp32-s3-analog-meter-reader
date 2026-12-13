#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The default Home Assistant identity of the device this firmware can
// replace (an AI-on-the-edge meter digitizer). HA matches a device by
// its identifier, so keeping these values keeps the existing device and
// all of its entities instead of adding a second one. A device with a
// configured name (see config_mqtt_effective_name) passes its own
// identity through the entity instead; NULL/empty fields here fall
// back to these defaults.
#define MQTT_DEVICE_IDENTIFIER "watermeter"
#define MQTT_DEVICE_NAME "watermeter"
#define MQTT_DEVICE_MODEL "Meter Digitizer"

// One entity of the flat topic scheme: one value per topic under
// `<device_name>/`, unique_id "<device_name>-<metric>". `state_topic`
// carries the value directly (no value_template), `metric` is the topic
// leaf and the unique_id suffix.
//
// `device_class`, `state_class` and `unit` are omitted when NULL or
// empty. `state_class` drives HA's statistics: "total_increasing" for a
// cumulative meter, "measurement" for an instantaneous value. The
// `origin` block names the software that published the discovery message
// (HA logs it and it helps with troubleshooting); omit it by leaving
// `origin_name` NULL.
typedef struct {
    const char *metric;
    const char *name;
    const char *state_topic;
    const char *device_class;
    const char *state_class;
    const char *unit;
    const char *origin_name;
    const char *origin_sw;
    // Runtime HA identity: device_identifier prefixes the unique_id and
    // lists as the device identifier, device_name names the device.
    // NULL/empty falls back to MQTT_DEVICE_IDENTIFIER / MQTT_DEVICE_NAME.
    const char *device_identifier;
    const char *device_name;
} mqtt_entity_t;

// Builds the retained discovery config for one entity (published to
// homeassistant/sensor/<device_identifier>/<metric>/config by net_mqtt).
// Returns the length written, or 0 if it didn't fit in `buf_len`.
size_t mqtt_payload_build_entity_discovery(const mqtt_entity_t *entity, char *buf, size_t buf_len);

// Everything the `<device_name>/main/json` blob carries. Every value is a
// string, the way the old device sent it:
// {"value":"135.6582","raw":"0013N.6582","pre":"135.6583",
//  "error":"N filled","rate":"0.000000","timestamp":"2026-12-07T10:00:00+0100"}
// `previous` is the last accepted reading before this one, `rate_per_hour`
// the change per hour since that one. Both are NAN/0 when there is no
// baseline yet, which prints as an empty string.
typedef struct {
    double value;
    int decimals;
    const char *raw;
    double previous;
    const char *error;
    double rate_per_hour;
    int64_t timestamp_s;
} mqtt_reading_json_t;

size_t mqtt_payload_build_reading_json(const mqtt_reading_json_t *reading, char *buf, size_t buf_len);

// The reading as one plain topic value, e.g. "135.6582". `decimals` digits
// after the point (a double: meter totals like 12345.6789 exceed a float's
// precision). Returns 0 and an empty string for NAN or when it doesn't fit.
size_t mqtt_payload_format_value(double value, int decimals, char *buf, size_t buf_len);

// Six decimals ("0.000000"), the old device's rate format; non-finite
// input prints as zero.
size_t mqtt_payload_format_rate(double rate, char *buf, size_t buf_len);

// ISO 8601 in local time with a numeric offset
// ("2026-12-07T10:00:00+0100"). An unset clock (timestamp_s <= 0) prints
// as an empty string: HA shows the entity as unknown instead of 1970.
size_t mqtt_payload_format_timestamp(int64_t timestamp_s, char *buf, size_t buf_len);

// "Release: 0.3.0 (Commit: a1ccda2)": the app version and the first seven
// characters of the ELF SHA, which is what the old device's fwVersion
// entity looked like.
size_t mqtt_payload_format_firmware_version(const char *version, const char *sha, char *buf, size_t buf_len);
