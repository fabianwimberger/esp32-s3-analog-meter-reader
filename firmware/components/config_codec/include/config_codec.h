#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "image_pipeline.h"

// Increment when the on-disk JSON shape changes. Decoding is tolerant
// (missing fields keep defaults, unknown ones are ignored), so a document
// from an older schema still loads; a field this version cannot represent
// simply comes back with its default.
#define CONFIG_SCHEMA_VERSION 13

// Sentinel for a ROI whose place wasn't in the JSON; normalize derives it
// from the old order + decimals scheme.
#define CONFIG_ROI_PLACE_UNSET INT32_MIN

#define CONFIG_MAX_ROIS 16
#define CONFIG_ROI_NAME_LEN 12

// Home Assistant device/topic identity (see config_mqtt_t.device_name):
// empty keeps the default name of the device this firmware replaces.
#define CONFIG_MQTT_DEVICE_NAME_MAX_LEN 24
#define CONFIG_MQTT_DEFAULT_DEVICE_NAME "watermeter"

// Geometry reuses image_pipeline's img_point_t/img_rect_t directly.

typedef struct {
    char ssid[33];     // IEEE 802.11 max SSID length (32) + NUL
    char password[65]; // WPA2-PSK max passphrase length (64) + NUL
} config_wifi_t;

typedef struct {
    bool is_set;
    uint8_t password_sha256[32];
} config_auth_t;

typedef enum {
    CONFIG_ROI_DIGIT = 0,
    CONFIG_ROI_ANALOG,
} config_roi_type_t;

// Intermediate scale points for an analog ROI (endpoints stay in
// min/max_*). Count 0 = legacy two-point linear scale.
#define CONFIG_ANALOG_INTERMEDIATE_POINTS_MAX 8

typedef struct {
    float angle;
    float value;
} config_scale_point_t;

typedef struct {
    // Used in upload file names ("dig1", "ana2").
    char name[CONFIG_ROI_NAME_LEN];
    config_roi_type_t type;
    // Power of ten this window reads: 0 = units, 1 = tens, -1 = tenths.
    // The source of truth for a window's place; windows are stored most
    // significant first after normalization.
    int place;
    // View coordinates (see image_view_to_frame), any size: the crop is
    // resized to the model's input.
    img_rect_t rect;
    // Analog only: needle angle -> value (meter_analog_scale_t semantics;
    // angles in degrees, 0 = up, clockwise, equal angles = full turn).
    float min_angle;
    float max_angle;
    float min_value;
    float max_value;
    bool ccw;
    // Analog only, 0 = off (default): fractional decimal places this dial
    // itself contributes beyond its place. The highest-place analog ROI
    // with decimals > 0 becomes the least significant reading position:
    // ROIs below it are ignored, and the published precision gains this
    // many places (see config_rois_precision).
    int decimals;
    // Analog only: intermediate (angle, value) scale points between the
    // endpoints, in increasing directed-offset order.
    config_scale_point_t scale_points[CONFIG_ANALOG_INTERMEDIATE_POINTS_MAX];
    uint8_t scale_point_count;
} config_roi_t;

// What the meter measures: drives the Home Assistant device_class,
// state_class and default unit (see config_meter_* below), so the entity
// lands in the Energy/Water/Gas dashboard without further setup.
typedef enum {
    CONFIG_METER_WATER = 0,
    CONFIG_METER_GAS,
    CONFIG_METER_ENERGY,
    CONFIG_METER_POWER,
    CONFIG_METER_NONE,
} config_meter_type_t;

typedef struct {
    bool enabled;
    char host[128];
    int port;
    char username[64];
    char password[64];
    // Omitted from the HA discovery payload when empty.
    char unit[16];
    config_meter_type_t meter_type;
    // HA device identity and topic prefix ("<name>/..."): empty keeps
    // the default "watermeter" device. A second meter on the same
    // broker sets its own name (e.g. "pressuremeter") so HA creates a
    // separate device instead of merging the two.
    char device_name[32];
} config_mqtt_t;

// HA discovery metadata for a meter type. device_class/default_unit are
// NULL for CONFIG_METER_NONE; state_class is always set ("measurement"
// for power and none, "total_increasing" for cumulative meters).
const char *config_meter_device_class(config_meter_type_t type);
const char *config_meter_state_class(config_meter_type_t type);
const char *config_meter_default_unit(config_meter_type_t type);
// Stable JSON/API name ("water", "gas", "energy", "power", "none").
const char *config_meter_type_name(config_meter_type_t type);
// Unknown names fall back to CONFIG_METER_WATER.
config_meter_type_t config_meter_type_from_name(const char *name);

// Effective HA device/topic identity: device_name when set and valid,
// else the default "watermeter". The stored name is validated on
// decode; this also guards a hand-built config struct.
const char *config_mqtt_effective_name(const config_mqtt_t *mqtt);
// True when name is empty (use the default) or 1-24 characters of
// [a-z0-9_-]: the cap keeps every "<name>/<path>" topic bounded, and
// the charset keeps names valid as HA identifiers and topic segments.
bool config_mqtt_device_name_is_valid(const char *name);

typedef struct {
    // TFTP image upload: after each successful read, the full camera frame
    // plus each ROI crop are WRQed as JPEGs under remote_dir. Plain TFTP
    // over UDP: no auth, no encryption, server must allow writes. LAN only.
    bool enabled;
    char host[128];
    int port;
    char remote_dir[64];
} config_tftp_t;

typedef struct {
    // Post-processing against the last accepted reading (see
    // meter_postprocess). All off by default, i.e. every valid reading is
    // reported as composed.
    bool use_previous;
    bool check_digit_increase;
    bool allow_negative_rate;
    double max_rate;
    double change_rate_threshold;
    unsigned pre_value_age_s;
} config_postprocess_t;

typedef struct {
    int schema_version;
    config_wifi_t wifi;
    config_auth_t auth;
    // Clockwise, applied to the frame before anything else.
    float rotation_deg;
    // Left-right flip of the rotated view (mirrored camera or reflection).
    bool mirror;
    // Sensor zoom: 1.0 is the full frame; >=1.7 crops the sensor to a
    // smaller 4:3 window (native pixels, no upscaling).
    float zoom;
    // Where the zoom window sits in the full frame, 0..1 (0.5 = centered).
    float zoom_x;
    float zoom_y;
    // ROIs are the meter's positions, most significant first; the last
    // `decimals` of them are after the decimal point.
    int decimals;
    int roi_count;
    config_roi_t rois[CONFIG_MAX_ROIS];
    config_postprocess_t postprocess;
    config_mqtt_t mqtt;
    config_tftp_t tftp;
} config_t;

// Defaults for a freshly-erased device: unconfigured WiFi, no auth,
// no ROIs, MQTT and TFTP disabled.
void config_set_defaults(config_t *out);

// Serialize to compact NUL-terminated JSON. Returns length written, or 0 if it didn't fit.
size_t config_encode_json(const config_t *cfg, char *buf, size_t buf_len);

// Parse JSON over defaults: missing fields keep defaults, so partial or
// older-schema documents still load. Returns false if not parseable JSON.
bool config_decode_json(const char *json, config_t *out);

// ROI list <-> JSON array, the same shape inside the stored config and
// in web_ui's setup API.
cJSON *config_rois_to_json(const config_roi_t *rois, int count);
// Returns how many ROIs were decoded (at most max).
int config_rois_from_json(const cJSON *array, config_roi_t *out, int max);

// Fills any unset place from the old order + decimals scheme, sorts the
// ROIs most significant first and sets *decimals to the number of places
// after the point. False (and the ROIs untouched) when the places are not
// a unique run of consecutive powers of ten.
bool config_rois_normalize(config_roi_t *rois, int *count, int *decimals);

// Effective (participating) ROI count for a read: rois are stored most
// significant first, so this is the index just past the highest-place
// analog ROI with decimals > 0, or the full count when none opts in.
// ROIs at or below the cutoff are ignored entirely.
int config_rois_effective_count(const config_roi_t *rois, int count);
// Published decimal places: max(0, -place + decimals) of the cutoff dial
// when one opts in, else the number of places below 1x (legacy behavior).
int config_rois_precision(const config_roi_t *rois, int count);
