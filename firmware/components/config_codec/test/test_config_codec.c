#include <string.h>

#include "unity.h"

#include "config_codec.h"

TEST_CASE("defaults are unconfigured", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);

    TEST_ASSERT_EQUAL(CONFIG_SCHEMA_VERSION, cfg.schema_version);
    TEST_ASSERT_EQUAL_STRING("", cfg.wifi.ssid);
    TEST_ASSERT_FALSE(cfg.auth.is_set);
    TEST_ASSERT_EQUAL(0, cfg.roi_count);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, cfg.rotation_deg);
    TEST_ASSERT_FALSE(cfg.mqtt.enabled);
    TEST_ASSERT_EQUAL(1883, cfg.mqtt.port);
    TEST_ASSERT_EQUAL(CONFIG_METER_WATER, cfg.mqtt.meter_type);
    TEST_ASSERT_FALSE(cfg.tftp.enabled);
    TEST_ASSERT_EQUAL(69, cfg.tftp.port);
}

TEST_CASE("round-trips MQTT settings through JSON", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.mqtt.enabled = true;
    strcpy(cfg.mqtt.host, "broker.local");
    cfg.mqtt.port = 8883;
    strcpy(cfg.mqtt.username, "meter");
    strcpy(cfg.mqtt.password, "s3cr3t");
    strcpy(cfg.mqtt.unit, "m3");
    cfg.mqtt.meter_type = CONFIG_METER_GAS;

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_TRUE(decoded.mqtt.enabled);
    TEST_ASSERT_EQUAL_STRING("broker.local", decoded.mqtt.host);
    TEST_ASSERT_EQUAL(8883, decoded.mqtt.port);
    TEST_ASSERT_EQUAL_STRING("meter", decoded.mqtt.username);
    TEST_ASSERT_EQUAL_STRING("s3cr3t", decoded.mqtt.password);
    // ASCII volume units are normalized to HA's superscript form.
    TEST_ASSERT_EQUAL_STRING("m³", decoded.mqtt.unit);
    TEST_ASSERT_EQUAL(CONFIG_METER_GAS, decoded.mqtt.meter_type);
}

TEST_CASE("mqtt device name defaults to watermeter and is omitted from JSON", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    TEST_ASSERT_EQUAL_STRING("", cfg.mqtt.device_name);
    TEST_ASSERT_EQUAL_STRING("watermeter", config_mqtt_effective_name(&cfg.mqtt));
    TEST_ASSERT_EQUAL_STRING("watermeter", CONFIG_MQTT_DEFAULT_DEVICE_NAME);

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));
    TEST_ASSERT_NULL(strstr(buf, "device_name"));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_EQUAL_STRING("", decoded.mqtt.device_name);
    TEST_ASSERT_EQUAL_STRING("watermeter", config_mqtt_effective_name(&decoded.mqtt));
    // A document without the key (older schema) keeps the default too.
    TEST_ASSERT_TRUE(config_decode_json("{\"schema_version\":12,\"mqtt\":{\"enabled\":true}}", &decoded));
    TEST_ASSERT_EQUAL_STRING("", decoded.mqtt.device_name);
}

TEST_CASE("mqtt device name round-trips when set", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    strcpy(cfg.mqtt.device_name, "pressuremeter");

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"device_name\":\"pressuremeter\""));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_EQUAL_STRING("pressuremeter", decoded.mqtt.device_name);
    TEST_ASSERT_EQUAL_STRING("pressuremeter", config_mqtt_effective_name(&decoded.mqtt));
}

TEST_CASE("mqtt device name validation follows the charset and length cap", "[config_codec]")
{
    TEST_ASSERT_TRUE(config_mqtt_device_name_is_valid(""));
    TEST_ASSERT_TRUE(config_mqtt_device_name_is_valid("pressuremeter"));
    TEST_ASSERT_TRUE(config_mqtt_device_name_is_valid("my-meter_01"));
    TEST_ASSERT_TRUE(config_mqtt_device_name_is_valid("abcdefghijklmnopqrstuvwx")); // exactly 24
    TEST_ASSERT_FALSE(config_mqtt_device_name_is_valid("abcdefghijklmnopqrstuvwxy")); // 25
    TEST_ASSERT_FALSE(config_mqtt_device_name_is_valid("Pressuremeter"));
    TEST_ASSERT_FALSE(config_mqtt_device_name_is_valid("my meter"));
    TEST_ASSERT_FALSE(config_mqtt_device_name_is_valid("my/meter"));
    TEST_ASSERT_FALSE(config_mqtt_device_name_is_valid("my.meter"));
    TEST_ASSERT_FALSE(config_mqtt_device_name_is_valid(NULL));
    TEST_ASSERT_EQUAL_STRING("watermeter", config_mqtt_effective_name(NULL));
}

TEST_CASE("an invalid or overlong stored device name is cleared on decode", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json("{\"mqtt\":{\"device_name\":\"Pressure Meter!\"}}", &decoded));
    TEST_ASSERT_EQUAL_STRING("", decoded.mqtt.device_name);
    TEST_ASSERT_EQUAL_STRING("watermeter", config_mqtt_effective_name(&decoded.mqtt));

    TEST_ASSERT_TRUE(config_decode_json("{\"mqtt\":{\"device_name\":\"abcdefghijklmnopqrstuvwxy\"}}",
                                        &decoded));
    TEST_ASSERT_EQUAL_STRING("", decoded.mqtt.device_name);

    // A valid name at the cap survives.
    TEST_ASSERT_TRUE(config_decode_json("{\"mqtt\":{\"device_name\":\"abcdefghijklmnopqrstuvwx\"}}",
                                        &decoded));
    TEST_ASSERT_EQUAL_STRING("abcdefghijklmnopqrstuvwx", decoded.mqtt.device_name);

    // Non-string values are ignored (default kept).
    TEST_ASSERT_TRUE(config_decode_json("{\"mqtt\":{\"device_name\":42}}", &decoded));
    TEST_ASSERT_EQUAL_STRING("", decoded.mqtt.device_name);
}

TEST_CASE("meter types map to Home Assistant metadata", "[config_codec]")
{
    TEST_ASSERT_EQUAL_STRING("water", config_meter_device_class(CONFIG_METER_WATER));
    TEST_ASSERT_EQUAL_STRING("gas", config_meter_device_class(CONFIG_METER_GAS));
    TEST_ASSERT_EQUAL_STRING("energy", config_meter_device_class(CONFIG_METER_ENERGY));
    TEST_ASSERT_EQUAL_STRING("power", config_meter_device_class(CONFIG_METER_POWER));
    TEST_ASSERT_NULL(config_meter_device_class(CONFIG_METER_NONE));

    TEST_ASSERT_EQUAL_STRING("total_increasing", config_meter_state_class(CONFIG_METER_WATER));
    TEST_ASSERT_EQUAL_STRING("total_increasing", config_meter_state_class(CONFIG_METER_ENERGY));
    TEST_ASSERT_EQUAL_STRING("measurement", config_meter_state_class(CONFIG_METER_POWER));
    TEST_ASSERT_EQUAL_STRING("measurement", config_meter_state_class(CONFIG_METER_NONE));

    TEST_ASSERT_EQUAL_STRING("m³", config_meter_default_unit(CONFIG_METER_WATER));
    TEST_ASSERT_EQUAL_STRING("m³", config_meter_default_unit(CONFIG_METER_GAS));
    TEST_ASSERT_EQUAL_STRING("kWh", config_meter_default_unit(CONFIG_METER_ENERGY));
    TEST_ASSERT_EQUAL_STRING("W", config_meter_default_unit(CONFIG_METER_POWER));
    TEST_ASSERT_NULL(config_meter_default_unit(CONFIG_METER_NONE));
}

TEST_CASE("a v6 document defaults to the water meter type", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json("{\"schema_version\":6,\"mqtt\":{\"enabled\":true}}", &decoded));
    TEST_ASSERT_EQUAL(CONFIG_METER_WATER, decoded.mqtt.meter_type);
}

TEST_CASE("round-trips TFTP settings through JSON", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.tftp.enabled = true;
    strcpy(cfg.tftp.host, "nas.local");
    cfg.tftp.port = 6969;
    strcpy(cfg.tftp.remote_dir, "meters");

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_TRUE(decoded.tftp.enabled);
    TEST_ASSERT_EQUAL_STRING("nas.local", decoded.tftp.host);
    TEST_ASSERT_EQUAL(6969, decoded.tftp.port);
    TEST_ASSERT_EQUAL_STRING("meters", decoded.tftp.remote_dir);
}

TEST_CASE("decoding a v1 document without tftp yields tftp defaults", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json("{\"schema_version\":1}", &decoded));
    TEST_ASSERT_FALSE(decoded.tftp.enabled);
    TEST_ASSERT_EQUAL(69, decoded.tftp.port);
    TEST_ASSERT_EQUAL_STRING("", decoded.tftp.host);
}

TEST_CASE("a v2 ftp object is ignored and yields tftp defaults", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"schema_version\":2,\"ftp\":{\"enabled\":true,\"host\":\"old.local\"}}", &decoded));
    TEST_ASSERT_FALSE(decoded.tftp.enabled);
    TEST_ASSERT_EQUAL_STRING("", decoded.tftp.host);
}

TEST_CASE("round-trips wifi credentials through JSON", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    strcpy(cfg.wifi.ssid, "my-network");
    strcpy(cfg.wifi.password, "hunter2");

    char buf[1024];
    size_t len = config_encode_json(&cfg, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, len);

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_EQUAL_STRING("my-network", decoded.wifi.ssid);
    TEST_ASSERT_EQUAL_STRING("hunter2", decoded.wifi.password);
}

TEST_CASE("round-trips an auth password hash through JSON", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.auth.is_set = true;
    for (int i = 0; i < 32; i++) {
        cfg.auth.password_sha256[i] = (uint8_t)i;
    }

    char buf[1024];
    config_encode_json(&cfg, buf, sizeof(buf));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_TRUE(decoded.auth.is_set);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(cfg.auth.password_sha256, decoded.auth.password_sha256, 32);
}

TEST_CASE("an older document with an alignment block still loads", "[config_codec]")
{
    // Alignment was removed from the schema; a stored document from before
    // that carries the block must decode without it instead of failing.
    const char *json = "{\"schema_version\":11,\"alignment\":{\"is_set\":true,\"ref_a_x\":12},"
                       "\"rotation\":2.5}";
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(json, &decoded));
    TEST_ASSERT_EQUAL_FLOAT(2.5f, decoded.rotation_deg);
    TEST_ASSERT_EQUAL(CONFIG_SCHEMA_VERSION, decoded.schema_version);
}

TEST_CASE("round-trips digit and analog ROIs, rotation and decimals", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.rotation_deg = 3.5f;
    cfg.mirror = true;
    cfg.decimals = 1;
    cfg.roi_count = 2;
    cfg.rois[0] = (config_roi_t){ .name = "dig1", .type = CONFIG_ROI_DIGIT, .place = 0,
                                  .rect = { 266, 120, 18, 32 } };
    cfg.rois[1] = (config_roi_t){ .name = "ana1", .type = CONFIG_ROI_ANALOG, .place = -1,
                                  .rect = { 172, 238, 80, 80 },
                                  .min_angle = 62.5f, .max_angle = 37.5f, .min_value = 0, .max_value = 200,
                                  .ccw = true };

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, 3.5f, decoded.rotation_deg);
    TEST_ASSERT_TRUE(decoded.mirror);
    TEST_ASSERT_EQUAL_INT(1, decoded.decimals);
    TEST_ASSERT_EQUAL_INT(2, decoded.roi_count);
    TEST_ASSERT_EQUAL_STRING("dig1", decoded.rois[0].name);
    TEST_ASSERT_EQUAL(CONFIG_ROI_DIGIT, decoded.rois[0].type);
    TEST_ASSERT_EQUAL_INT(0, decoded.rois[0].place);
    TEST_ASSERT_EQUAL_INT(266, decoded.rois[0].rect.x);
    TEST_ASSERT_EQUAL_INT(32, decoded.rois[0].rect.height);
    TEST_ASSERT_EQUAL_STRING("ana1", decoded.rois[1].name);
    TEST_ASSERT_EQUAL(CONFIG_ROI_ANALOG, decoded.rois[1].type);
    TEST_ASSERT_EQUAL_INT(-1, decoded.rois[1].place);
    TEST_ASSERT_EQUAL_INT(80, decoded.rois[1].rect.width);
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, 62.5f, decoded.rois[1].min_angle);
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, 37.5f, decoded.rois[1].max_angle);
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, 200.0f, decoded.rois[1].max_value);
    TEST_ASSERT_TRUE(decoded.rois[1].ccw);
}

TEST_CASE("analog dial decimals round-trip; omitted when off", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.roi_count = 1;
    cfg.rois[0] = (config_roi_t){ .name = "ana1", .type = CONFIG_ROI_ANALOG, .place = 0,
                                  .rect = { 10, 20, 80, 80 }, .min_value = 0, .max_value = 4, .decimals = 2 };

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"decimals\":2"));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_EQUAL_INT(2, decoded.rois[0].decimals);

    // Default off encodes without the per-ROI key (pre-decimals shape).
    decoded.rois[0].decimals = 0;
    char *rois_json = cJSON_PrintUnformatted(config_rois_to_json(decoded.rois, decoded.roi_count));
    TEST_ASSERT_NOT_NULL(rois_json);
    TEST_ASSERT_NULL(strstr(rois_json, "\"decimals\""));
    cJSON_free(rois_json);
}

TEST_CASE("dial decimals decode defaults to off and clamps", "[config_codec]")
{
    config_t decoded;
    // v12 watermeter shape: no per-ROI decimals anywhere.
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"schema_version\":12,\"decimals\":1,\"rois\":["
        "{\"name\":\"dig1\",\"type\":\"digit\",\"place\":0,\"x\":0,\"y\":0,\"w\":10,\"h\":10},"
        "{\"name\":\"ana1\",\"type\":\"analog\",\"place\":-1,\"x\":0,\"y\":0,\"w\":10,\"h\":10}]}",
        &decoded));
    TEST_ASSERT_EQUAL_INT(0, decoded.rois[0].decimals);
    TEST_ASSERT_EQUAL_INT(0, decoded.rois[1].decimals);
    TEST_ASSERT_EQUAL_INT(2, config_rois_effective_count(decoded.rois, decoded.roi_count));
    TEST_ASSERT_EQUAL_INT(1, config_rois_precision(decoded.rois, decoded.roi_count));

    // Digit decimals are forced off; analog values clamp to 0..2.
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"rois\":["
        "{\"name\":\"dig1\",\"type\":\"digit\",\"place\":0,\"decimals\":2,\"x\":0,\"y\":0,\"w\":10,\"h\":10},"
        "{\"name\":\"ana1\",\"type\":\"analog\",\"place\":-1,\"decimals\":9,\"x\":0,\"y\":0,\"w\":10,\"h\":10}]}",
        &decoded));
    TEST_ASSERT_EQUAL_INT(0, decoded.rois[0].decimals);
    TEST_ASSERT_EQUAL_INT(2, decoded.rois[1].decimals);
}

TEST_CASE("effective count and precision follow the highest opted-in dial", "[config_codec]")
{
    config_roi_t single[1] = { { .type = CONFIG_ROI_ANALOG, .place = 0, .decimals = 2 } };
    TEST_ASSERT_EQUAL_INT(1, config_rois_effective_count(single, 1));
    TEST_ASSERT_EQUAL_INT(2, config_rois_precision(single, 1));

    config_roi_t mixed[3] = { { .type = CONFIG_ROI_DIGIT, .place = 1 },
                              { .type = CONFIG_ROI_ANALOG, .place = 0, .decimals = 2 },
                              { .type = CONFIG_ROI_ANALOG, .place = -1, .decimals = 0 } };
    TEST_ASSERT_EQUAL_INT(2, config_rois_effective_count(mixed, 3));
    TEST_ASSERT_EQUAL_INT(2, config_rois_precision(mixed, 3));

    config_roi_t sub[1] = { { .type = CONFIG_ROI_ANALOG, .place = -1, .decimals = 2 } };
    TEST_ASSERT_EQUAL_INT(3, config_rois_precision(sub, 1));

    config_roi_t tens[1] = { { .type = CONFIG_ROI_ANALOG, .place = 1, .decimals = 1 } };
    TEST_ASSERT_EQUAL_INT(0, config_rois_precision(tens, 1));

    config_roi_t legacy[3] = { { .type = CONFIG_ROI_DIGIT, .place = 0 },
                               { .type = CONFIG_ROI_ANALOG, .place = -1 },
                               { .type = CONFIG_ROI_ANALOG, .place = -2 } };
    TEST_ASSERT_EQUAL_INT(3, config_rois_effective_count(legacy, 3));
    TEST_ASSERT_EQUAL_INT(2, config_rois_precision(legacy, 3));
}

TEST_CASE("analog scale points round-trip; omitted when empty", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.roi_count = 1;
    cfg.rois[0] = (config_roi_t){ .name = "ana1", .type = CONFIG_ROI_ANALOG, .place = 0,
                                  .rect = { 10, 20, 80, 80 }, .min_angle = 225, .max_angle = 135,
                                  .min_value = 0, .max_value = 4,
                                  .scale_points = { { 292.5f, 1 }, { 0.0f, 2 }, { 67.5f, 3 } },
                                  .scale_point_count = 3 };

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));
    TEST_ASSERT_NOT_NULL(strstr(buf, "\"scale_points\""));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_EQUAL_INT(3, decoded.rois[0].scale_point_count);
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 292.5f, decoded.rois[0].scale_points[0].angle);
    TEST_ASSERT_FLOAT_WITHIN(1e-3f, 2.0f, decoded.rois[0].scale_points[1].value);

    decoded.rois[0].scale_point_count = 0;
    char *rois_json = cJSON_PrintUnformatted(config_rois_to_json(decoded.rois, decoded.roi_count));
    TEST_ASSERT_NOT_NULL(rois_json);
    TEST_ASSERT_NULL(strstr(rois_json, "\"scale_points\""));
    cJSON_free(rois_json);
}

TEST_CASE("invalid scale points are dropped by normalize", "[config_codec]")
{
    config_roi_t rois[1] = { { .type = CONFIG_ROI_ANALOG, .place = 0, .min_angle = 225, .max_angle = 135,
                               .min_value = 0, .max_value = 200,
                               .scale_points = { { 10.0f, 50 }, { 5.0f, 100 } }, .scale_point_count = 2 } };
    int count = 1, decimals = 0;
    TEST_ASSERT_TRUE(config_rois_normalize(rois, &count, &decimals));
    TEST_ASSERT_EQUAL_INT(0, rois[0].scale_point_count);

    rois[0].scale_points[0] = (config_scale_point_t){ 292.5f, 50 };
    rois[0].scale_points[1] = (config_scale_point_t){ 0.0f, 100 };
    rois[0].scale_point_count = 2;
    TEST_ASSERT_TRUE(config_rois_normalize(rois, &count, &decimals));
    TEST_ASSERT_EQUAL_INT(2, rois[0].scale_point_count);
}

TEST_CASE("a v10 config migrates places from its order and decimals", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"schema_version\":10,\"decimals\":2,\"rois\":["
        "{\"name\":\"dig1\",\"type\":\"digit\",\"x\":0,\"y\":0,\"w\":10,\"h\":10},"
        "{\"name\":\"ana1\",\"type\":\"analog\",\"x\":0,\"y\":0,\"w\":10,\"h\":10}]}",
        &decoded));
    TEST_ASSERT_EQUAL(CONFIG_SCHEMA_VERSION, decoded.schema_version);
    TEST_ASSERT_EQUAL_INT(-1, decoded.rois[0].place);
    TEST_ASSERT_EQUAL_INT(-2, decoded.rois[1].place);
    TEST_ASSERT_EQUAL_INT(2, decoded.decimals);
}

TEST_CASE("normalize sorts most significant first and rejects gaps", "[config_codec]")
{
    config_roi_t rois[2] = { { .place = -1 }, { .place = 0 } };
    int count = 2, decimals = 0;
    TEST_ASSERT_TRUE(config_rois_normalize(rois, &count, &decimals));
    TEST_ASSERT_EQUAL_INT(0, rois[0].place);
    TEST_ASSERT_EQUAL_INT(-1, rois[1].place);
    TEST_ASSERT_EQUAL_INT(1, decimals);

    rois[0].place = 1;
    rois[1].place = -1;
    TEST_ASSERT_FALSE(config_rois_normalize(rois, &count, &decimals));
}

TEST_CASE("round-trips post-processing settings through JSON", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    cfg.postprocess.use_previous = true;
    cfg.postprocess.check_digit_increase = true;
    cfg.postprocess.allow_negative_rate = true;
    cfg.postprocess.max_rate = 0.05;
    cfg.postprocess.change_rate_threshold = 0.02;
    cfg.postprocess.pre_value_age_s = 720;

    char buf[1024];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));

    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(buf, &decoded));
    TEST_ASSERT_TRUE(decoded.postprocess.use_previous);
    TEST_ASSERT_TRUE(decoded.postprocess.check_digit_increase);
    TEST_ASSERT_TRUE(decoded.postprocess.allow_negative_rate);
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 0.05, decoded.postprocess.max_rate);
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 0.02, decoded.postprocess.change_rate_threshold);
    TEST_ASSERT_EQUAL_UINT(720, decoded.postprocess.pre_value_age_s);
}

TEST_CASE("post-processing defaults to off for an older schema", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json("{\"schema_version\":5,\"decimals\":3}", &decoded));
    TEST_ASSERT_FALSE(decoded.postprocess.use_previous);
    TEST_ASSERT_FALSE(decoded.postprocess.check_digit_increase);
    TEST_ASSERT_EQUAL_DOUBLE(0.0, decoded.postprocess.max_rate);
}

TEST_CASE("analog angles are read as degrees, never rescaled", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"decimals\":1,\"rois\":["
        "{\"name\":\"ana1\",\"type\":\"analog\",\"place\":-1,\"x\":1,\"y\":2,\"w\":80,\"h\":80,"
        "\"min_angle\":225,\"max_angle\":135,\"min_value\":0,\"max_value\":200,\"ccw\":false}]}",
        &decoded));
    TEST_ASSERT_EQUAL(CONFIG_SCHEMA_VERSION, decoded.schema_version);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 225.0f, decoded.rois[0].min_angle);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 135.0f, decoded.rois[0].max_angle);
}

TEST_CASE("a fully populated config fits the NVS blob budget", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    memset(cfg.wifi.ssid, 'w', sizeof(cfg.wifi.ssid) - 1);
    memset(cfg.wifi.password, 'p', sizeof(cfg.wifi.password) - 1);
    memset(cfg.mqtt.host, 'm', sizeof(cfg.mqtt.host) - 1);
    memset(cfg.mqtt.username, 'u', sizeof(cfg.mqtt.username) - 1);
    memset(cfg.mqtt.password, 'q', sizeof(cfg.mqtt.password) - 1);
    memset(cfg.tftp.host, 't', sizeof(cfg.tftp.host) - 1);
    memset(cfg.tftp.remote_dir, 'd', sizeof(cfg.tftp.remote_dir) - 1);
    cfg.auth.is_set = true;
    cfg.rotation_deg = -123.456f;
    cfg.roi_count = CONFIG_MAX_ROIS;
    for (int i = 0; i < CONFIG_MAX_ROIS; i++) {
        cfg.rois[i] = (config_roi_t){ .type = CONFIG_ROI_ANALOG, .rect = { 1234, 1234, 1234, 1234 },
                                      .min_angle = 12.345f, .max_angle = 67.891f,
                                      .min_value = -1234.5f, .max_value = 12345.6f };
        memset(cfg.rois[i].name, 'n', CONFIG_ROI_NAME_LEN - 1);
    }

    char buf[8192];
    TEST_ASSERT_GREATER_THAN(0, config_encode_json(&cfg, buf, sizeof(buf)));
}

TEST_CASE("a v4 single roi object is ignored", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"schema_version\":4,\"roi_is_set\":true,\"roi\":{\"x\":1,\"y\":2,\"width\":30,\"height\":48}}",
        &decoded));
    TEST_ASSERT_EQUAL(0, decoded.roi_count);
}

TEST_CASE("decoding garbage fails and leaves defaults", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_FALSE(config_decode_json("not json", &decoded));
    TEST_ASSERT_EQUAL_STRING("", decoded.wifi.ssid);
}

TEST_CASE("decoding an empty object yields defaults", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json("{}", &decoded));
    TEST_ASSERT_FALSE(decoded.auth.is_set);
    TEST_ASSERT_EQUAL(0, decoded.roi_count);
}

TEST_CASE("a truncated buffer fails to encode and returns 0", "[config_codec]")
{
    config_t cfg;
    config_set_defaults(&cfg);
    strcpy(cfg.wifi.ssid, "my-network");

    char tiny[4];
    TEST_ASSERT_EQUAL(0, config_encode_json(&cfg, tiny, sizeof(tiny)));
}

TEST_CASE("a v3 power object is ignored", "[config_codec]")
{
    config_t decoded;
    TEST_ASSERT_TRUE(config_decode_json(
        "{\"schema_version\":3,\"power\":{\"battery_mode\":true}}", &decoded));
    TEST_ASSERT_FALSE(decoded.mqtt.enabled);
}
