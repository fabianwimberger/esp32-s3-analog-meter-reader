#include "net_mqtt_payload.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

static bool append(char *buf, size_t buf_len, size_t *off, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf + *off, buf_len - *off, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= buf_len - *off) {
        return false;
    }
    *off += (size_t)n;
    return true;
}

static bool non_empty(const char *s)
{
    return s != NULL && s[0] != '\0';
}

static size_t format_into(char *buf, size_t buf_len, const char *fmt, ...)
{
    if (buf == NULL || buf_len == 0) {
        return 0;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, buf_len, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= buf_len) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

size_t mqtt_payload_build_entity_discovery(const mqtt_entity_t *entity, char *buf, size_t buf_len)
{
    const char *identifier =
        non_empty(entity->device_identifier) ? entity->device_identifier : MQTT_DEVICE_IDENTIFIER;
    const char *device_name = non_empty(entity->device_name) ? entity->device_name : MQTT_DEVICE_NAME;

    size_t off = 0;
    bool ok = append(buf, buf_len, &off,
                     "{\"name\":\"%s\",\"unique_id\":\"%s-%s\",\"state_topic\":\"%s\"",
                     entity->name, identifier, entity->metric, entity->state_topic);

    if (ok && non_empty(entity->device_class)) {
        ok = append(buf, buf_len, &off, ",\"device_class\":\"%s\"", entity->device_class);
    }
    if (ok && non_empty(entity->state_class)) {
        ok = append(buf, buf_len, &off, ",\"state_class\":\"%s\"", entity->state_class);
    }
    if (ok && non_empty(entity->unit)) {
        ok = append(buf, buf_len, &off, ",\"unit_of_measurement\":\"%s\"", entity->unit);
    }
    if (ok && non_empty(entity->origin_name)) {
        ok = append(buf, buf_len, &off, ",\"origin\":{\"name\":\"%s\"", entity->origin_name);
        if (ok && non_empty(entity->origin_sw)) {
            ok = append(buf, buf_len, &off, ",\"sw_version\":\"%s\"", entity->origin_sw);
        }
        if (ok) {
            ok = append(buf, buf_len, &off, "}");
        }
    }
    if (ok) {
        ok = append(buf, buf_len, &off,
                    ",\"device\":{\"identifiers\":[\"%s\"],"
                    "\"name\":\"%s\","
                    "\"model\":\"" MQTT_DEVICE_MODEL "\"}}",
                    identifier, device_name);
    }

    return ok ? off : 0;
}

size_t mqtt_payload_format_value(double value, int decimals, char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return 0;
    }
    buf[0] = '\0';
    if (isnan(value) || isinf(value)) {
        return 0;
    }
    int precision = decimals < 0 ? 0 : (decimals > 9 ? 9 : decimals);
    return format_into(buf, buf_len, "%.*f", precision, value);
}

size_t mqtt_payload_format_rate(double rate, char *buf, size_t buf_len)
{
    if (!isfinite(rate)) {
        rate = 0.0;
    }
    return format_into(buf, buf_len, "%.6f", rate);
}

size_t mqtt_payload_format_timestamp(int64_t timestamp_s, char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return 0;
    }
    buf[0] = '\0';
    if (timestamp_s <= 0) {
        return 0;
    }

    time_t as_time = (time_t)timestamp_s;
    struct tm local;
    if (localtime_r(&as_time, &local) == NULL) {
        return 0;
    }

    // struct tm carries no UTC offset (picolibc has no tm_gmtoff), so it
    // is derived by reading the local wall clock back as if it were UTC.
    struct tm local_as_utc = local;
    int64_t local_epoch = (int64_t)timegm(&local_as_utc);
    int offset_min = (int)((local_epoch - timestamp_s) / 60);
    char sign = offset_min < 0 ? '-' : '+';
    int offset_abs = offset_min < 0 ? -offset_min : offset_min;

    return format_into(buf, buf_len, "%04d-%02d-%02dT%02d:%02d:%02d%c%02d%02d", local.tm_year + 1900,
                       local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec, sign,
                       offset_abs / 60, offset_abs % 60);
}

size_t mqtt_payload_format_firmware_version(const char *version, const char *sha, char *buf, size_t buf_len)
{
    return format_into(buf, buf_len, "Release: %s (Commit: %.7s)", version != NULL ? version : "",
                       sha != NULL ? sha : "");
}

size_t mqtt_payload_build_reading_json(const mqtt_reading_json_t *reading, char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return 0;
    }

    char value[32];
    char previous[32];
    char rate[32];
    char timestamp[40];
    mqtt_payload_format_value(reading->value, reading->decimals, value, sizeof(value));
    mqtt_payload_format_value(reading->previous, reading->decimals, previous, sizeof(previous));
    mqtt_payload_format_rate(reading->rate_per_hour, rate, sizeof(rate));
    mqtt_payload_format_timestamp(reading->timestamp_s, timestamp, sizeof(timestamp));

    return format_into(buf, buf_len,
                       "{\"value\":\"%s\",\"raw\":\"%s\",\"pre\":\"%s\",\"error\":\"%s\",\"rate\":\"%s\","
                       "\"timestamp\":\"%s\"}",
                       value, reading->raw != NULL ? reading->raw : "", previous,
                       reading->error != NULL ? reading->error : "", rate, timestamp);
}
