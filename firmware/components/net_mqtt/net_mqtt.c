#include "net_mqtt.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mqtt_client.h"

#include "cpu_temp.h"
#include "net_mqtt_payload.h"
#include "net_wifi.h"

static const char *TAG = "net_mqtt";

// One entry per entity of the old device. Reading entities come first, so
// a reconnect before the first read can skip them and keep the broker's
// retained values. `path` is the topic under "<device_name>/" (built in
// net_mqtt_init from the effective name); the delta since the last
// accepted reading has no entity of its own (the old device's 17 don't
// include it) and lives at "<device_name>/main/changeabsolut". `unit`
// is NULL where the configured meter unit applies (value and the two
// rates), patched in net_mqtt_init.
typedef enum {
    E_VALUE = 0,
    E_RAW,
    E_ERROR,
    E_TIMESTAMP,
    E_JSON,
    E_RATE_PER_TIME,
    E_RATE_PER_ROUND,
    E_UPTIME,
    E_FREE_MEM,
    E_RSSI,
    E_CPU_TEMP,
    E_INTERVAL,
    E_IP,
    E_MAC,
    E_HOSTNAME,
    E_FW_VERSION,
    E_STATUS,
    E_COUNT,
} entity_t;

typedef struct {
    const char *metric;
    const char *name;
    const char *path;
    const char *device_class;
    const char *state_class;
    const char *unit;
} entity_desc_t;

static const entity_desc_t s_entities[E_COUNT] = {
    [E_VALUE] = { "value", "Value", "main/value", NULL, NULL, NULL },
    [E_RAW] = { "raw", "Raw", "main/raw", NULL, NULL, NULL },
    [E_ERROR] = { "error", "Error", "main/error", NULL, NULL, NULL },
    [E_TIMESTAMP] = { "timestamp", "Timestamp", "main/timestamp", "timestamp", NULL, NULL },
    [E_JSON] = { "json", "JSON", "main/json", NULL, NULL, NULL },
    [E_RATE_PER_TIME] = { "rate_per_time_unit", "Rate per time unit", "main/rate_per_time_unit", NULL, NULL,
                          NULL },
    [E_RATE_PER_ROUND] = { "rate_per_digitization_round", "Rate per digitization round",
                           "main/rate_per_digitization_round", NULL, NULL, NULL },
    [E_UPTIME] = { "uptime", "Uptime", "uptime", "duration", "total_increasing", "s" },
    [E_FREE_MEM] = { "freeMem", "Free memory", "freeMem", NULL, "measurement", "B" },
    [E_RSSI] = { "wifiRSSI", "WiFi RSSI", "wifiRSSI", "signal_strength", "measurement", "dBm" },
    [E_CPU_TEMP] = { "CPUtemp", "CPU temperature", "CPUtemp", "temperature", "measurement", "°C" },
    [E_INTERVAL] = { "interval", "Interval", "interval", NULL, "measurement", "min" },
    [E_IP] = { "IP", "IP", "IP", NULL, NULL, NULL },
    [E_MAC] = { "MAC", "MAC", "MAC", NULL, NULL, NULL },
    [E_HOSTNAME] = { "hostname", "Hostname", "hostname", NULL, NULL, NULL },
    [E_FW_VERSION] = { "fwVersion", "Firmware version", "fwVersion", NULL, NULL, NULL },
    [E_STATUS] = { "status", "Status", "status", NULL, NULL, NULL },
};

static esp_mqtt_client_handle_t s_client;
static char s_device_id[32];
// Effective HA identity (config_mqtt_effective_name) and the topics
// derived from it in net_mqtt_init: one state topic per entity, the
// changeabsolut topic and the status (last-will) topic.
static char s_device_name[32];
static char s_state_topics[E_COUNT][64];
static char s_change_abs_topic[64];
static char s_lwt_topic[64];
static char s_value_class[16];
static char s_value_state_class[24];
static char s_unit[16];
static char s_rate_unit[24];
static char s_version[32];
static unsigned s_read_interval_min;
static bool s_connected;

// Last reading's values, kept so a reconnect republishes them instead of
// leaving HA with whatever the broker retained from before the restart.
typedef struct {
    bool have_value;
    double value;
    int decimals;
    bool have_previous;
    double previous;
    // Delta to the last accepted reading, and that delta per hour.
    double change_abs;
    double rate_per_hour;
    // When the value was accepted; 0 while the clock is unset.
    int64_t timestamp_s;
    char raw[32];
    char error[192];
} reading_state_t;

static reading_state_t s_reading;

// Retained, QoS 1 like the rest of the scheme. `esp_mqtt_client_enqueue`
// keeps the read task off the network: the MQTT task writes the message
// and a full outbox only costs a logged warning, never a blocked read.
static void publish_topic(const char *topic, const char *payload, int len)
{
    if (!s_connected || s_client == NULL) {
        return;
    }
    int msg_id = esp_mqtt_client_enqueue(s_client, topic, payload, len, 1, true, false);
    if (msg_id < 0) {
        ESP_LOGW(TAG, "publish to %s not queued (%d)", topic, msg_id);
    }
}

static size_t copy_text(const char *text, char *buf, size_t buf_len)
{
    if (text == NULL || text[0] == '\0' || buf == NULL || buf_len == 0) {
        return 0;
    }
    size_t len = strlen(text);
    if (len >= buf_len) {
        return 0;
    }
    memcpy(buf, text, len + 1);
    return len;
}

static size_t format_mac(char *buf, size_t buf_len)
{
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        return 0;
    }
    int n = snprintf(buf, buf_len, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4],
                     mac[5]);
    return n > 0 && (size_t)n < buf_len ? (size_t)n : 0;
}

static size_t format_hostname(char *buf, size_t buf_len)
{
    if (net_wifi_hostname(buf, buf_len)) {
        return strlen(buf);
    }
    // Not set up yet: the hardware id is still a real name for this device.
    return copy_text(s_device_id, buf, buf_len);
}

// The value of one entity's state topic; 0 means "nothing to say yet"
// (no reading, no link, no temperature), so the retained topic stays.
static size_t build_entity_state(entity_t id, char *buf, size_t buf_len)
{
    char aux[40];
    mqtt_reading_json_t reading = {
        .value = s_reading.have_value ? s_reading.value : NAN,
        .decimals = s_reading.decimals,
        .raw = s_reading.raw,
        .previous = s_reading.have_previous ? s_reading.previous : NAN,
        .error = s_reading.error,
        .rate_per_hour = s_reading.rate_per_hour,
        .timestamp_s = s_reading.timestamp_s,
    };

    switch (id) {
    case E_VALUE:
        return mqtt_payload_format_value(reading.value, reading.decimals, buf, buf_len);
    case E_RAW:
        return copy_text(s_reading.raw, buf, buf_len);
    case E_ERROR:
        return copy_text(s_reading.error, buf, buf_len);
    case E_TIMESTAMP:
        return mqtt_payload_format_timestamp(reading.timestamp_s, buf, buf_len);
    case E_JSON:
        return s_reading.have_value ? mqtt_payload_build_reading_json(&reading, buf, buf_len) : 0;
    case E_RATE_PER_TIME:
        return s_reading.have_value ? mqtt_payload_format_rate(s_reading.rate_per_hour, buf, buf_len) : 0;
    case E_RATE_PER_ROUND:
        return s_reading.have_value ? mqtt_payload_format_rate(s_reading.change_abs, buf, buf_len) : 0;
    case E_UPTIME:
        return (size_t)snprintf(buf, buf_len, "%llu", (unsigned long long)(esp_timer_get_time() / 1000000));
    case E_FREE_MEM:
        return (size_t)snprintf(buf, buf_len, "%u", (unsigned)esp_get_free_heap_size());
    case E_RSSI:
        return (size_t)snprintf(buf, buf_len, "%d", net_wifi_rssi());
    case E_CPU_TEMP: {
        float celsius;
        if (!cpu_temp_read(&celsius)) {
            return 0;
        }
        return (size_t)snprintf(buf, buf_len, "%.1f", (double)celsius);
    }
    case E_INTERVAL:
        return (size_t)snprintf(buf, buf_len, "%u", s_read_interval_min);
    case E_IP:
        if (!net_wifi_connected(aux, sizeof(aux))) {
            return 0;
        }
        return (size_t)snprintf(buf, buf_len, "%s", aux);
    case E_MAC:
        return format_mac(buf, buf_len);
    case E_HOSTNAME:
        return format_hostname(buf, buf_len);
    case E_FW_VERSION:
        // The descriptor's app_elf_sha256 is the raw digest; the string
        // helper is the hex form the old device's commit field showed.
        return mqtt_payload_format_firmware_version(s_version, esp_app_get_elf_sha256_str(), buf, buf_len);
    case E_STATUS:
        return (size_t)snprintf(buf, buf_len, "connected");
    case E_COUNT:
        break;
    }
    return 0;
}

static bool is_reading_entity(entity_t id)
{
    return id <= E_RATE_PER_ROUND;
}

static void publish_state(bool on_connect)
{
    char payload[512];
    for (int i = 0; i < E_COUNT; i++) {
        // A reconnect before the first read leaves the broker's retained
        // reading topics alone rather than blanking them.
        if (on_connect && is_reading_entity((entity_t)i) && !s_reading.have_value) {
            continue;
        }
        size_t len = build_entity_state((entity_t)i, payload, sizeof(payload));
        if (len > 0) {
            publish_topic(s_state_topics[i], payload, (int)len);
        }
    }

    if (!on_connect || s_reading.have_value) {
        size_t len = mqtt_payload_format_rate(s_reading.change_abs, payload, sizeof(payload));
        if (len > 0) {
            publish_topic(s_change_abs_topic, payload, (int)len);
        }
    }
}

static void publish_discovery(void)
{
    char payload[512];
    char topic[96];
    for (int i = 0; i < E_COUNT; i++) {
        mqtt_entity_t entity = {
            .metric = s_entities[i].metric,
            .name = s_entities[i].name,
            .state_topic = s_state_topics[i],
            .device_class = s_entities[i].device_class,
            .state_class = s_entities[i].state_class,
            .unit = s_entities[i].unit,
            .origin_name = s_device_name,
            .origin_sw = s_version,
            .device_identifier = s_device_name,
            .device_name = s_device_name,
        };
        if (i == E_VALUE) {
            entity.device_class = s_value_class;
            entity.state_class = s_value_state_class;
            entity.unit = s_unit;
        } else if (i == E_RATE_PER_TIME) {
            entity.state_class = "measurement";
            entity.unit = s_rate_unit;
        } else if (i == E_RATE_PER_ROUND) {
            entity.state_class = "measurement";
            entity.unit = s_unit;
        }

        size_t len = mqtt_payload_build_entity_discovery(&entity, payload, sizeof(payload));
        if (len == 0) {
            ESP_LOGE(TAG, "discovery for %s didn't fit its buffer", s_entities[i].metric);
            continue;
        }
        snprintf(topic, sizeof(topic), "homeassistant/sensor/%s/%s/config", s_device_name,
                 s_entities[i].metric);
        publish_topic(topic, payload, (int)len);
    }
}

// Removes the entities and topics this firmware published before it took
// over `watermeter`: an empty retained payload deletes an HA discovery
// config, so the install doesn't end up with the old device entry next to
// the kept one.
static void clear_previous_scheme(void)
{
    char topic[96];
    snprintf(topic, sizeof(topic), "homeassistant/sensor/%s/config", s_device_id);
    publish_topic(topic, "", 0);
    snprintf(topic, sizeof(topic), "homeassistant/sensor/%s_status/config", s_device_id);
    publish_topic(topic, "", 0);
    snprintf(topic, sizeof(topic), "esp32-s3-meter/%s/state", s_device_id);
    publish_topic(topic, "", 0);
    snprintf(topic, sizeof(topic), "esp32-s3-meter/%s/availability", s_device_id);
    publish_topic(topic, "", 0);
}

static void event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    (void)event_data;

    if (event_id == MQTT_EVENT_CONNECTED) {
        ESP_LOGI(TAG, "connected to broker");
        s_connected = true;
        // Discovery first, so a first-time HA sees the entities before
        // their values; both are retained, so the order only matters for
        // that first connection.
        publish_discovery();
        // Overwrites the retained "disconnected" last will from a drop.
        publish_state(true);
        clear_previous_scheme();
    } else if (event_id == MQTT_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "disconnected from broker");
        s_connected = false;
    }
}

esp_err_t net_mqtt_init(const config_mqtt_t *cfg, const char *device_id, uint32_t read_interval_ms)
{
    // Every topic derives from the effective name, so the default name
    // reproduces the old device's scheme byte for byte.
    snprintf(s_device_name, sizeof(s_device_name), "%s", config_mqtt_effective_name(cfg));
    for (int i = 0; i < E_COUNT; i++) {
        snprintf(s_state_topics[i], sizeof(s_state_topics[i]), "%s/%s", s_device_name, s_entities[i].path);
    }
    snprintf(s_change_abs_topic, sizeof(s_change_abs_topic), "%s/main/changeabsolut", s_device_name);
    snprintf(s_lwt_topic, sizeof(s_lwt_topic), "%s/status", s_device_name);

    strncpy(s_device_id, device_id, sizeof(s_device_id) - 1);
    s_device_id[sizeof(s_device_id) - 1] = '\0';
    s_read_interval_min = (read_interval_ms + 30000) / 60000;
    snprintf(s_version, sizeof(s_version), "%s", esp_app_get_description()->version);

    // Device class and state class tell Home Assistant how to file the
    // reading (Energy/Water/Gas dashboard, long-term statistics). The
    // unit defaults per meter type; the stored unit overrides it.
    const char *device_class = config_meter_device_class(cfg->meter_type);
    const char *default_unit = config_meter_default_unit(cfg->meter_type);
    const char *unit = cfg->unit[0] != '\0' ? cfg->unit : default_unit;
    snprintf(s_value_class, sizeof(s_value_class), "%s", device_class != NULL ? device_class : "");
    snprintf(s_value_state_class, sizeof(s_value_state_class), "%s", config_meter_state_class(cfg->meter_type));
    snprintf(s_unit, sizeof(s_unit), "%s", unit != NULL ? unit : "");
    if (s_unit[0] != '\0') {
        snprintf(s_rate_unit, sizeof(s_rate_unit), "%s/h", s_unit);
    }

    char uri[160];
    snprintf(uri, sizeof(uri), "mqtt://%s:%d", cfg->host, cfg->port);

    esp_mqtt_client_config_t config = {
        .broker.address.uri = uri,
        .credentials.client_id = device_id,
        .credentials.username = cfg->username[0] ? cfg->username : NULL,
        .credentials.authentication.password = cfg->password[0] ? cfg->password : NULL,
        // The status entity is the connection state, so the last will
        // doubles as its "offline" value.
        .session.last_will = {
            .topic = s_lwt_topic,
            .msg = "disconnected",
            .qos = 1,
            .retain = 1,
        },
    };

    s_client = esp_mqtt_client_init(&config);
    if (s_client == NULL) {
        return ESP_FAIL;
    }

    esp_err_t err = esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, event_handler, NULL);
    if (err != ESP_OK) {
        return err;
    }

    return esp_mqtt_client_start(s_client);
}

esp_err_t net_mqtt_publish_reading(const net_mqtt_reading_t *reading)
{
    if (reading == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    int64_t now = time(NULL);
    snprintf(s_reading.raw, sizeof(s_reading.raw), "%s", reading->raw_text != NULL ? reading->raw_text : "");
    snprintf(s_reading.error, sizeof(s_reading.error), "%s", reading->error != NULL ? reading->error : "");

    if (!isnan(reading->value)) {
        if (reading->accepted) {
            double previous = s_reading.have_value ? s_reading.value : NAN;
            if (!isnan(previous)) {
                s_reading.have_previous = true;
                s_reading.previous = previous;
                s_reading.change_abs = reading->value - previous;
                // Rate needs two timestamps; without a clock it stays 0
                // rather than claiming a rate over an unknown span.
                if (now > 0 && s_reading.timestamp_s > 0 && now > s_reading.timestamp_s) {
                    s_reading.rate_per_hour =
                        s_reading.change_abs * 3600.0 / (double)(now - s_reading.timestamp_s);
                } else {
                    s_reading.rate_per_hour = 0.0;
                }
            } else {
                s_reading.have_previous = false;
                s_reading.change_abs = 0.0;
                s_reading.rate_per_hour = 0.0;
            }
            s_reading.timestamp_s = now;
        }
        // A rejected read publishes the last accepted value it reports
        // (and the error), but leaves the delta's baseline alone.
        s_reading.value = reading->value;
        s_reading.decimals = reading->decimals;
        s_reading.have_value = true;
    }

    if (!s_connected) {
        return ESP_OK;
    }
    publish_state(false);
    return ESP_OK;
}
