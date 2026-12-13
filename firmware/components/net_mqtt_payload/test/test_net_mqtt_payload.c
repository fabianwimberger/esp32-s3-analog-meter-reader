#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "unity.h"

#include "net_mqtt_payload.h"

// The old device's entities: unique_id "watermeter-<metric>", one state
// topic each, and the same HA device (matched by its identifier).
static mqtt_entity_t make_entity(const char *metric, const char *name, const char *state_topic)
{
    mqtt_entity_t entity = {
        .metric = metric,
        .name = name,
        .state_topic = state_topic,
        .origin_name = MQTT_DEVICE_IDENTIFIER,
        .origin_sw = "0.3.0",
    };
    return entity;
}

TEST_CASE("value discovery keeps the old device's reading entity", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = make_entity("value", "Value", "watermeter/main/value");
    entity.device_class = "water";
    entity.state_class = "total_increasing";
    entity.unit = "m³";

    char buf[512];
    size_t len = mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_EQUAL(strlen(buf), len);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unique_id\":\"watermeter-value\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state_topic\":\"watermeter/main/value\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"device_class\":\"water\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state_class\":\"total_increasing\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unit_of_measurement\":\"m³\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"origin\":{\"name\":\"watermeter\",\"sw_version\":\"0.3.0\"}"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"identifiers\":[\"watermeter\"]"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"name\":\"watermeter\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"model\":\"Meter Digitizer\""));
}

TEST_CASE("json discovery is a plain entity with no unit, class or state class", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = make_entity("json", "JSON", "watermeter/main/json");

    char buf[512];
    size_t len = mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unique_id\":\"watermeter-json\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state_topic\":\"watermeter/main/json\""));
    TEST_ASSERT_NULL(strstr(buf, "device_class"));
    TEST_ASSERT_NULL(strstr(buf, "state_class"));
    TEST_ASSERT_NULL(strstr(buf, "unit_of_measurement"));
    TEST_ASSERT_NULL(strstr(buf, "value_template"));
}

TEST_CASE("status discovery reads the connection state topic", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = make_entity("status", "Status", "watermeter/status");

    char buf[512];
    size_t len = mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unique_id\":\"watermeter-status\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state_topic\":\"watermeter/status\""));
    TEST_ASSERT_NULL(strstr(buf, "unit_of_measurement"));
    TEST_ASSERT_NULL(strstr(buf, "device_class"));
}

TEST_CASE("discovery omits the origin block when it is not given", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = {
        .metric = "uptime",
        .name = "Uptime",
        .state_topic = "watermeter/uptime",
        .device_class = "duration",
        .state_class = "total_increasing",
        .unit = "s",
    };

    char buf[512];
    mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_NULL(strstr(buf, "origin"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unit_of_measurement\":\"s\""));
}

TEST_CASE("custom device identity drives unique_id, identifiers and device name", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = make_entity("value", "Value", "pressuremeter/main/value");
    entity.device_identifier = "pressuremeter";
    entity.device_name = "pressuremeter";
    entity.origin_name = "pressuremeter";
    entity.device_class = "pressure";
    entity.state_class = "measurement";
    entity.unit = "bar";

    char buf[512];
    size_t len = mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unique_id\":\"pressuremeter-value\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"state_topic\":\"pressuremeter/main/value\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"origin\":{\"name\":\"pressuremeter\",\"sw_version\":\"0.3.0\"}"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"identifiers\":[\"pressuremeter\"]"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"name\":\"pressuremeter\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"model\":\"Meter Digitizer\""));
    TEST_ASSERT_NULL(strstr(buf, "watermeter"));
}

TEST_CASE("discovery without device identity keeps the watermeter default", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = make_entity("value", "Value", "watermeter/main/value");
    // device_identifier/device_name stay NULL (make_entity doesn't set them).

    char buf[512];
    size_t len = mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unique_id\":\"watermeter-value\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"identifiers\":[\"watermeter\"]"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"name\":\"watermeter\""));

    // Empty strings fall back to the default identity as well.
    entity.device_identifier = "";
    entity.device_name = "";
    len = mqtt_payload_build_entity_discovery(&entity, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"unique_id\":\"watermeter-value\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"identifiers\":[\"watermeter\"]"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"name\":\"watermeter\""));
}

TEST_CASE("discovery payload fails to fit a too-small buffer", "[net_mqtt_payload]")
{
    mqtt_entity_t entity = make_entity("value", "Value", "watermeter/main/value");
    char tiny[8];
    TEST_ASSERT_EQUAL(0, mqtt_payload_build_entity_discovery(&entity, tiny, sizeof(tiny)));
}

TEST_CASE("reading json carries every field as a string, like the old device", "[net_mqtt_payload]")
{
    setenv("TZ", "Europe/Vienna", 1);
    tzset();

    mqtt_reading_json_t reading = {
        .value = 135.6582,
        .decimals = 4,
        .raw = "0013N.6582",
        .previous = 135.6583,
        .error = "N filled",
        .rate_per_hour = 0.0,
        .timestamp_s = 1796634000, // 2026-12-07T10:00:00+0100
    };
    char buf[384];
    size_t len = mqtt_payload_build_reading_json(&reading, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_EQUAL_STRING(
        "{\"value\":\"135.6582\",\"raw\":\"0013N.6582\",\"pre\":\"135.6583\",\"error\":\"N filled\","
        "\"rate\":\"0.000000\",\"timestamp\":\"2026-12-07T10:00:00+0100\"}",
        buf);
}

TEST_CASE("reading json leaves missing values and the unset clock empty", "[net_mqtt_payload]")
{
    mqtt_reading_json_t reading = {
        .value = NAN,
        .decimals = 2,
        .raw = "",
        .previous = NAN,
        .error = "no error",
        .rate_per_hour = 0.0,
        .timestamp_s = 0,
    };
    char buf[384];
    size_t len = mqtt_payload_build_reading_json(&reading, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_EQUAL_STRING(
        "{\"value\":\"\",\"raw\":\"\",\"pre\":\"\",\"error\":\"no error\",\"rate\":\"0.000000\",\"timestamp\":\"\"}",
        buf);
}

TEST_CASE("reading json prints the rate with six decimals", "[net_mqtt_payload]")
{
    setenv("TZ", "UTC", 1);
    tzset();

    mqtt_reading_json_t reading = {
        .value = 12.5,
        .decimals = 1,
        .raw = "012.5",
        .previous = 12.4,
        .error = "no error",
        .rate_per_hour = 0.1234567,
        .timestamp_s = 1796634000,
    };
    char buf[384];
    mqtt_payload_build_reading_json(&reading, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"rate\":\"0.123457\""));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"pre\":\"12.4\""));
}

TEST_CASE("timestamp is ISO 8601 in local time with a numeric offset", "[net_mqtt_payload]")
{
    setenv("TZ", "UTC", 1);
    tzset();

    char buf[40];
    size_t len = mqtt_payload_format_timestamp(1796634000, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_EQUAL_STRING("2026-12-07T09:00:00+0000", buf);
}

TEST_CASE("timestamp is empty before the clock is set", "[net_mqtt_payload]")
{
    char buf[40];
    TEST_ASSERT_EQUAL(0, mqtt_payload_format_timestamp(0, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("", buf);
}

TEST_CASE("firmware version names the release and the short commit", "[net_mqtt_payload]")
{
    char buf[80];
    size_t len = mqtt_payload_format_firmware_version("0.3.0", "a1ccda2f00d1", buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);
    TEST_ASSERT_EQUAL_STRING("Release: 0.3.0 (Commit: a1ccda2)", buf);
}

TEST_CASE("value formatting keeps the reading's precision", "[net_mqtt_payload]")
{
    char buf[32];
    mqtt_payload_format_value(12345.6789, 4, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("12345.6789", buf);
    mqtt_payload_format_value(12.4, 0, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("12", buf);
}

TEST_CASE("value formatting refuses a value that doesn't exist", "[net_mqtt_payload]")
{
    char buf[32];
    TEST_ASSERT_EQUAL(0, mqtt_payload_format_value(NAN, 2, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("", buf);
}

TEST_CASE("rate formatting always prints six decimals", "[net_mqtt_payload]")
{
    char buf[32];
    mqtt_payload_format_rate(0.001, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("0.001000", buf);
    mqtt_payload_format_rate(NAN, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("0.000000", buf);
}
