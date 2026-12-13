#include "config_codec.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void config_set_defaults(config_t *out)
{
    memset(out, 0, sizeof(*out));
    out->schema_version = CONFIG_SCHEMA_VERSION;
    out->mqtt.port = 1883;
    out->tftp.port = 69;
    out->zoom = 1.0f;
    out->zoom_x = 0.5f;
    out->zoom_y = 0.5f;
}

static void hex_encode(const uint8_t *data, size_t len, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = digits[data[i] >> 4];
        out[i * 2 + 1] = digits[data[i] & 0x0f];
    }
    out[len * 2] = '\0';
}

static bool hex_decode(const char *hex, uint8_t *out, size_t out_len)
{
    if (strlen(hex) != out_len * 2) {
        return false;
    }
    for (size_t i = 0; i < out_len; i++) {
        unsigned int byte;
        if (sscanf(hex + i * 2, "%2x", &byte) != 1) {
            return false;
        }
        out[i] = (uint8_t)byte;
    }
    return true;
}

// Floats go out rounded to 3 decimals: a float like 0.1 would otherwise
// print as 0.10000000149011612 in the stored JSON and the setup API.
static double round3(float v)
{
    return round((double)v * 1000.0) / 1000.0;
}

static int get_int(const cJSON *obj, const char *key, int fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

static float get_float(const cJSON *obj, const char *key, float fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(item) ? (float)item->valuedouble : fallback;
}

static double get_double(const cJSON *obj, const char *key, double fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(item) ? item->valuedouble : fallback;
}

static void get_string(const cJSON *obj, const char *key, char *out, size_t out_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        strncpy(out, item->valuestring, out_len - 1);
        out[out_len - 1] = '\0';
    }
}

static bool get_bool(const cJSON *obj, const char *key, bool fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsBool(item) ? cJSON_IsTrue(item) : fallback;
}

static const char *const METER_TYPE_NAMES[] = { "water", "gas", "energy", "power", "none" };

const char *config_meter_type_name(config_meter_type_t type)
{
    int index = (int)type;
    if (index < 0 || index >= (int)(sizeof(METER_TYPE_NAMES) / sizeof(METER_TYPE_NAMES[0]))) {
        return METER_TYPE_NAMES[CONFIG_METER_WATER];
    }
    return METER_TYPE_NAMES[index];
}

config_meter_type_t config_meter_type_from_name(const char *name)
{
    for (int i = 0; i < (int)(sizeof(METER_TYPE_NAMES) / sizeof(METER_TYPE_NAMES[0])); i++) {
        if (strcmp(name, METER_TYPE_NAMES[i]) == 0) {
            return (config_meter_type_t)i;
        }
    }
    return CONFIG_METER_WATER;
}

const char *config_meter_device_class(config_meter_type_t type)
{
    switch (type) {
    case CONFIG_METER_WATER:
        return "water";
    case CONFIG_METER_GAS:
        return "gas";
    case CONFIG_METER_ENERGY:
        return "energy";
    case CONFIG_METER_POWER:
        return "power";
    default:
        return NULL;
    }
}

const char *config_meter_state_class(config_meter_type_t type)
{
    return type == CONFIG_METER_WATER || type == CONFIG_METER_GAS || type == CONFIG_METER_ENERGY
               ? "total_increasing"
               : "measurement";
}

const char *config_meter_default_unit(config_meter_type_t type)
{
    switch (type) {
    case CONFIG_METER_WATER:
    case CONFIG_METER_GAS:
        return "m³";
    case CONFIG_METER_ENERGY:
        return "kWh";
    case CONFIG_METER_POWER:
        return "W";
    default:
        return NULL;
    }
}

bool config_mqtt_device_name_is_valid(const char *name)
{
    if (name == NULL) {
        return false;
    }
    size_t len = strlen(name);
    if (len == 0) {
        return true;
    }
    if (len > CONFIG_MQTT_DEVICE_NAME_MAX_LEN) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

const char *config_mqtt_effective_name(const config_mqtt_t *mqtt)
{
    if (mqtt != NULL && mqtt->device_name[0] != '\0' && config_mqtt_device_name_is_valid(mqtt->device_name)) {
        return mqtt->device_name;
    }
    return CONFIG_MQTT_DEFAULT_DEVICE_NAME;
}

// An invalid or overlong stored name falls back to the default instead
// of publishing under a broken identity.
static void sanitize_device_name(char *name)
{
    if (!config_mqtt_device_name_is_valid(name)) {
        name[0] = '\0';
    }
}

// Home Assistant only accepts the superscript forms for volume units;
// users type "m3".
static void normalize_unit(char *unit)
{
    if (strcmp(unit, "m3") == 0) {
        strcpy(unit, "m³");
    } else if (strcmp(unit, "ft3") == 0) {
        strcpy(unit, "ft³");
    }
}

cJSON *config_rois_to_json(const config_roi_t *rois, int count)
{
    cJSON *array = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        const config_roi_t *roi = &rois[i];
        cJSON *obj = cJSON_CreateObject();
        cJSON_AddStringToObject(obj, "name", roi->name);
        cJSON_AddStringToObject(obj, "type", roi->type == CONFIG_ROI_ANALOG ? "analog" : "digit");
        cJSON_AddNumberToObject(obj, "place", roi->place);
        cJSON_AddNumberToObject(obj, "x", roi->rect.x);
        cJSON_AddNumberToObject(obj, "y", roi->rect.y);
        cJSON_AddNumberToObject(obj, "w", roi->rect.width);
        cJSON_AddNumberToObject(obj, "h", roi->rect.height);
        if (roi->type == CONFIG_ROI_ANALOG) {
            cJSON_AddNumberToObject(obj, "min_angle", round3(roi->min_angle));
            cJSON_AddNumberToObject(obj, "max_angle", round3(roi->max_angle));
            cJSON_AddNumberToObject(obj, "min_value", round3(roi->min_value));
            cJSON_AddNumberToObject(obj, "max_value", round3(roi->max_value));
            cJSON_AddBoolToObject(obj, "ccw", roi->ccw);
            if (roi->decimals > 0) {
                // Omitted when 0 so unchanged configs encode byte-identical
                // to pre-decimals firmware (upgrade/downgrade safe).
                cJSON_AddNumberToObject(obj, "decimals", roi->decimals);
            }
            if (roi->scale_point_count > 0) {
                cJSON *points = cJSON_CreateArray();
                for (int i = 0; i < roi->scale_point_count && i < CONFIG_ANALOG_INTERMEDIATE_POINTS_MAX; i++) {
                    cJSON *point = cJSON_CreateObject();
                    cJSON_AddNumberToObject(point, "angle", round3(roi->scale_points[i].angle));
                    cJSON_AddNumberToObject(point, "value", round3(roi->scale_points[i].value));
                    cJSON_AddItemToArray(points, point);
                }
                cJSON_AddItemToObject(obj, "scale_points", points);
            }
        }
        cJSON_AddItemToArray(array, obj);
    }
    return array;
}

int config_rois_from_json(const cJSON *array, config_roi_t *out, int max)
{
    int count = 0;
    const cJSON *obj;
    cJSON_ArrayForEach(obj, array)
    {
        if (count >= max) {
            break;
        }
        if (!cJSON_IsObject(obj)) {
            continue;
        }
        config_roi_t *roi = &out[count++];
        memset(roi, 0, sizeof(*roi));
        get_string(obj, "name", roi->name, sizeof(roi->name));
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(obj, "type");
        roi->type = cJSON_IsString(type) && strcmp(type->valuestring, "analog") == 0 ? CONFIG_ROI_ANALOG
                                                                                     : CONFIG_ROI_DIGIT;
        roi->place = get_int(obj, "place", CONFIG_ROI_PLACE_UNSET);
        roi->rect.x = get_int(obj, "x", 0);
        roi->rect.y = get_int(obj, "y", 0);
        roi->rect.width = get_int(obj, "w", 0);
        roi->rect.height = get_int(obj, "h", 0);
        roi->min_angle = get_float(obj, "min_angle", 0.0f);
        roi->max_angle = get_float(obj, "max_angle", 0.0f);
        roi->min_value = get_float(obj, "min_value", 0.0f);
        roi->max_value = get_float(obj, "max_value", 10.0f);
        roi->ccw = get_bool(obj, "ccw", false);
        roi->decimals = 0;
        if (roi->type == CONFIG_ROI_ANALOG) {
            int d = get_int(obj, "decimals", 0);
            roi->decimals = d < 0 ? 0 : (d > 2 ? 2 : d);
            const cJSON *points = cJSON_GetObjectItemCaseSensitive(obj, "scale_points");
            if (cJSON_IsArray(points)) {
                const cJSON *point;
                cJSON_ArrayForEach(point, points)
                {
                    if (roi->scale_point_count >= CONFIG_ANALOG_INTERMEDIATE_POINTS_MAX ||
                        !cJSON_IsObject(point)) {
                        continue;
                    }
                    const cJSON *angle = cJSON_GetObjectItemCaseSensitive(point, "angle");
                    const cJSON *value = cJSON_GetObjectItemCaseSensitive(point, "value");
                    if (!cJSON_IsNumber(angle) || !cJSON_IsNumber(value)) {
                        continue;
                    }
                    roi->scale_points[roi->scale_point_count].angle = (float)angle->valuedouble;
                    roi->scale_points[roi->scale_point_count].value = (float)value->valuedouble;
                    roi->scale_point_count++;
                }
            }
        }
    }
    return count;
}

static double directed_wrap(double v)
{
    double r = fmod(v, 360.0);
    return r < 0.0 ? r + 360.0 : r;
}

// Drops intermediate scale points that cannot describe a monotonic
// piecewise scale (offsets not strictly increasing inside the sweep, or
// values not monotonic in travel order): the stored linear endpoints
// then apply, exactly as configs without intermediates.
static void validate_scale_points(config_roi_t *roi)
{
    if (roi->scale_point_count == 0) {
        return;
    }
    if (roi->scale_point_count > CONFIG_ANALOG_INTERMEDIATE_POINTS_MAX ||
        roi->max_value == roi->min_value) {
        roi->scale_point_count = 0;
        return;
    }
    double sweep = directed_wrap(roi->ccw ? (double)roi->min_angle - roi->max_angle
                                         : (double)roi->max_angle - roi->min_angle);
    if (sweep == 0.0) {
        sweep = 360.0;
    }
    double dir = roi->max_value > roi->min_value ? 1.0 : -1.0;
    double prev_offset = 0.0;
    double prev_value = roi->min_value;
    for (int i = 0; i < roi->scale_point_count; i++) {
        double off = directed_wrap(roi->ccw ? (double)roi->min_angle - roi->scale_points[i].angle
                                           : (double)roi->scale_points[i].angle - roi->min_angle);
        if (!(off > prev_offset && off < sweep) ||
            (roi->scale_points[i].value - prev_value) * dir <= 0.0) {
            roi->scale_point_count = 0;
            return;
        }
        prev_offset = off;
        prev_value = roi->scale_points[i].value;
    }
    if ((roi->max_value - prev_value) * dir <= 0.0) {
        roi->scale_point_count = 0;
    }
}

bool config_rois_normalize(config_roi_t *rois, int *count, int *decimals)
{
    int n = *count;
    if (n < 0 || n > CONFIG_MAX_ROIS) {
        return false;
    }
    // Heap, not stack: 16 ROIs with scale points outgrow small task stacks.
    config_roi_t *work = (config_roi_t *)malloc(sizeof(config_roi_t) * CONFIG_MAX_ROIS);
    if (work == NULL) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        work[i] = rois[i];
        if (work[i].place == CONFIG_ROI_PLACE_UNSET) {
            work[i].place = (n - 1 - i) - *decimals;
        }
    }
    // Most significant first (insertion sort; at most 16 windows).
    for (int i = 1; i < n; i++) {
        config_roi_t key = work[i];
        int j = i - 1;
        while (j >= 0 && work[j].place < key.place) {
            work[j + 1] = work[j];
            j--;
        }
        work[j + 1] = key;
    }
    for (int i = 1; i < n; i++) {
        if (work[i].place != work[i - 1].place - 1) {
            free(work);
            return false;
        }
    }
    int after = 0;
    for (int i = 0; i < n; i++) {
        if (work[i].type == CONFIG_ROI_ANALOG) {
            if (work[i].decimals < 0) {
                work[i].decimals = 0;
            } else if (work[i].decimals > 2) {
                work[i].decimals = 2;
            }
            validate_scale_points(&work[i]);
        } else {
            work[i].decimals = 0;
            work[i].scale_point_count = 0;
        }
        if (work[i].place < 0) {
            after++;
        }
    }
    memcpy(rois, work, sizeof(work[0]) * (size_t)n);
    free(work);
    *decimals = after;
    return true;
}

int config_rois_effective_count(const config_roi_t *rois, int count)
{
    // ROIs are stored most significant first: the first analog ROI with
    // decimals > 0 is the cutoff; everything below it is ignored.
    for (int i = 0; i < count; i++) {
        if (rois[i].type == CONFIG_ROI_ANALOG && rois[i].decimals > 0) {
            return i + 1;
        }
    }
    return count;
}

int config_rois_precision(const config_roi_t *rois, int count)
{
    for (int i = 0; i < count; i++) {
        if (rois[i].type == CONFIG_ROI_ANALOG && rois[i].decimals > 0) {
            int precision = -rois[i].place + rois[i].decimals;
            return precision < 0 ? 0 : precision;
        }
    }
    int precision = 0;
    for (int i = 0; i < count; i++) {
        if (rois[i].place < 0) {
            precision++;
        }
    }
    return precision;
}

size_t config_encode_json(const config_t *cfg, char *buf, size_t buf_len)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", cfg->schema_version);
    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddStringToObject(wifi, "ssid", cfg->wifi.ssid);
    cJSON_AddStringToObject(wifi, "password", cfg->wifi.password);

    cJSON *auth = cJSON_AddObjectToObject(root, "auth");
    cJSON_AddBoolToObject(auth, "is_set", cfg->auth.is_set);
    if (cfg->auth.is_set) {
        char hex[sizeof(cfg->auth.password_sha256) * 2 + 1];
        hex_encode(cfg->auth.password_sha256, sizeof(cfg->auth.password_sha256), hex);
        cJSON_AddStringToObject(auth, "password_sha256", hex);
    }

    cJSON_AddNumberToObject(root, "rotation", round3(cfg->rotation_deg));
    cJSON_AddBoolToObject(root, "mirror", cfg->mirror);
    cJSON_AddNumberToObject(root, "zoom", cfg->zoom);
    cJSON_AddNumberToObject(root, "zoom_x", cfg->zoom_x);
    cJSON_AddNumberToObject(root, "zoom_y", cfg->zoom_y);
    cJSON_AddNumberToObject(root, "decimals", cfg->decimals);
    cJSON_AddItemToObject(root, "rois", config_rois_to_json(cfg->rois, cfg->roi_count));

    cJSON *post = cJSON_AddObjectToObject(root, "postprocess");
    cJSON_AddBoolToObject(post, "use_previous", cfg->postprocess.use_previous);
    cJSON_AddBoolToObject(post, "check_digit_increase", cfg->postprocess.check_digit_increase);
    cJSON_AddBoolToObject(post, "allow_negative_rate", cfg->postprocess.allow_negative_rate);
    cJSON_AddNumberToObject(post, "max_rate", cfg->postprocess.max_rate);
    cJSON_AddNumberToObject(post, "change_rate_threshold", cfg->postprocess.change_rate_threshold);
    cJSON_AddNumberToObject(post, "pre_value_age_s", cfg->postprocess.pre_value_age_s);

    cJSON *mqtt = cJSON_AddObjectToObject(root, "mqtt");
    cJSON_AddBoolToObject(mqtt, "enabled", cfg->mqtt.enabled);
    cJSON_AddStringToObject(mqtt, "host", cfg->mqtt.host);
    cJSON_AddNumberToObject(mqtt, "port", cfg->mqtt.port);
    cJSON_AddStringToObject(mqtt, "username", cfg->mqtt.username);
    cJSON_AddStringToObject(mqtt, "password", cfg->mqtt.password);
    cJSON_AddStringToObject(mqtt, "unit", cfg->mqtt.unit);
    cJSON_AddStringToObject(mqtt, "meter_type", config_meter_type_name(cfg->mqtt.meter_type));
    // Omitted when empty so default configs keep the pre-device_name shape.
    if (cfg->mqtt.device_name[0] != '\0') {
        cJSON_AddStringToObject(mqtt, "device_name", cfg->mqtt.device_name);
    }

    cJSON *tftp = cJSON_AddObjectToObject(root, "tftp");
    cJSON_AddBoolToObject(tftp, "enabled", cfg->tftp.enabled);
    cJSON_AddStringToObject(tftp, "host", cfg->tftp.host);
    cJSON_AddNumberToObject(tftp, "port", cfg->tftp.port);
    cJSON_AddStringToObject(tftp, "remote_dir", cfg->tftp.remote_dir);

    bool ok = cJSON_PrintPreallocated(root, buf, (int)buf_len, false);
    cJSON_Delete(root);
    return ok ? strlen(buf) : 0;
}

bool config_decode_json(const char *json, config_t *out)
{
    config_set_defaults(out);

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        return false;
    }

    out->schema_version = get_int(root, "schema_version", CONFIG_SCHEMA_VERSION);
    // Migrate older schemas here as the format evolves.

    const cJSON *wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    if (cJSON_IsObject(wifi)) {
        get_string(wifi, "ssid", out->wifi.ssid, sizeof(out->wifi.ssid));
        get_string(wifi, "password", out->wifi.password, sizeof(out->wifi.password));
    }

    const cJSON *auth = cJSON_GetObjectItemCaseSensitive(root, "auth");
    if (cJSON_IsObject(auth)) {
        out->auth.is_set = get_bool(auth, "is_set", false);
        if (out->auth.is_set) {
            const cJSON *hash = cJSON_GetObjectItemCaseSensitive(auth, "password_sha256");
            out->auth.is_set = cJSON_IsString(hash) && hash->valuestring != NULL &&
                                hex_decode(hash->valuestring, out->auth.password_sha256,
                                           sizeof(out->auth.password_sha256));
        }
    }

    out->rotation_deg = get_float(root, "rotation", 0.0f);
    out->zoom = get_float(root, "zoom", 1.0f);
    if (out->zoom < 1.0f) {
        out->zoom = 1.0f;
    }
    out->zoom_x = get_float(root, "zoom_x", 0.5f);
    out->zoom_y = get_float(root, "zoom_y", 0.5f);
    if (out->zoom_x < 0.0f) out->zoom_x = 0.0f;
    if (out->zoom_x > 1.0f) out->zoom_x = 1.0f;
    if (out->zoom_y < 0.0f) out->zoom_y = 0.0f;
    if (out->zoom_y > 1.0f) out->zoom_y = 1.0f;
    out->mirror = get_bool(root, "mirror", false);
    out->decimals = get_int(root, "decimals", 0);
    const cJSON *rois = cJSON_GetObjectItemCaseSensitive(root, "rois");
    if (cJSON_IsArray(rois)) {
        out->roi_count = config_rois_from_json(rois, out->rois, CONFIG_MAX_ROIS);
        config_rois_normalize(out->rois, &out->roi_count, &out->decimals);
    }

    const cJSON *post = cJSON_GetObjectItemCaseSensitive(root, "postprocess");
    if (cJSON_IsObject(post)) {
        out->postprocess.use_previous = get_bool(post, "use_previous", false);
        out->postprocess.check_digit_increase = get_bool(post, "check_digit_increase", false);
        out->postprocess.allow_negative_rate = get_bool(post, "allow_negative_rate", false);
        out->postprocess.max_rate = get_double(post, "max_rate", 0.0);
        out->postprocess.change_rate_threshold = get_double(post, "change_rate_threshold", 0.0);
        out->postprocess.pre_value_age_s = (unsigned)get_int(post, "pre_value_age_s", 0);
    }

    const cJSON *mqtt = cJSON_GetObjectItemCaseSensitive(root, "mqtt");
    if (cJSON_IsObject(mqtt)) {
        out->mqtt.enabled = get_bool(mqtt, "enabled", false);
        get_string(mqtt, "host", out->mqtt.host, sizeof(out->mqtt.host));
        out->mqtt.port = get_int(mqtt, "port", 1883);
        get_string(mqtt, "username", out->mqtt.username, sizeof(out->mqtt.username));
        get_string(mqtt, "password", out->mqtt.password, sizeof(out->mqtt.password));
        get_string(mqtt, "unit", out->mqtt.unit, sizeof(out->mqtt.unit));
        normalize_unit(out->mqtt.unit);
        get_string(mqtt, "device_name", out->mqtt.device_name, sizeof(out->mqtt.device_name));
        sanitize_device_name(out->mqtt.device_name);
        const cJSON *meter_type = cJSON_GetObjectItemCaseSensitive(mqtt, "meter_type");
        if (cJSON_IsString(meter_type) && meter_type->valuestring != NULL) {
            out->mqtt.meter_type = config_meter_type_from_name(meter_type->valuestring);
        }
    }

    const cJSON *tftp = cJSON_GetObjectItemCaseSensitive(root, "tftp");
    if (cJSON_IsObject(tftp)) {
        out->tftp.enabled = get_bool(tftp, "enabled", false);
        get_string(tftp, "host", out->tftp.host, sizeof(out->tftp.host));
        out->tftp.port = get_int(tftp, "port", 69);
        get_string(tftp, "remote_dir", out->tftp.remote_dir, sizeof(out->tftp.remote_dir));
    }
    // A document from an older schema decodes through defaults above; it
    // is stored again in the current shape on the next save.
    out->schema_version = CONFIG_SCHEMA_VERSION;

    cJSON_Delete(root);
    return true;
}
