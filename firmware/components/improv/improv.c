#include "improv.h"

#include <stdio.h>
#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "config_store.h"
#include "improv_codec.h"
#include "net_wifi.h"

static const char *TAG = "improv";

// Joining a network takes a few seconds; esp-web-tools waits longer.
#define JOIN_TIMEOUT_MS 20000
// Long enough for the final packets to leave before the restart.
#define RESTART_DELAY_MS 1000
#define MAX_NETWORKS 16
// Holds a scan's result array and the credentials on its stack.
#define TASK_STACK_SIZE 6144

static char s_device_name[32];

static void send_frame(const uint8_t *frame, size_t len)
{
    if (len > 0) {
        // Bounded wait: with no host attached the TX buffer never drains.
        usb_serial_jtag_write_bytes(frame, len, pdMS_TO_TICKS(50));
    }
}

static void send_state(improv_state_t state)
{
    uint8_t frame[IMPROV_MAX_PACKET];
    const uint8_t data = (uint8_t)state;
    send_frame(frame, improv_build_packet(IMPROV_TYPE_CURRENT_STATE, &data, 1, frame, sizeof(frame)));
}

static void send_error(improv_error_t error)
{
    uint8_t frame[IMPROV_MAX_PACKET];
    const uint8_t data = (uint8_t)error;
    send_frame(frame, improv_build_packet(IMPROV_TYPE_ERROR_STATE, &data, 1, frame, sizeof(frame)));
}

static void send_result(improv_command_t command, const char *const *strings, size_t count)
{
    uint8_t frame[IMPROV_MAX_PACKET];
    send_frame(frame, improv_build_rpc_result(command, strings, count, frame, sizeof(frame)));
}

// Provisioned means joined; the URL points the installer at the web UI.
static void send_current_state(void)
{
    char ip[16];
    if (!net_wifi_connected(ip, sizeof(ip))) {
        send_state(IMPROV_STATE_READY);
        return;
    }
    char url[32];
    snprintf(url, sizeof(url), "http://%s/", ip);
    const char *strings[] = { url };
    send_state(IMPROV_STATE_PROVISIONED);
    send_result(IMPROV_CMD_GET_CURRENT_STATE, strings, 1);
}

static void send_networks(void)
{
    net_wifi_network_t networks[MAX_NETWORKS];
    int count = net_wifi_scan(networks, MAX_NETWORKS);
    for (int i = 0; i < count; i++) {
        char rssi[8];
        snprintf(rssi, sizeof(rssi), "%d", networks[i].rssi);
        const char *strings[] = { networks[i].ssid, rssi, networks[i].secure ? "YES" : "NO" };
        send_result(IMPROV_CMD_GET_WIFI_NETWORKS, strings, 3);
    }
    send_result(IMPROV_CMD_GET_WIFI_NETWORKS, NULL, 0);
}

static void restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS));
    esp_restart();
}

// Credentials are saved only once they joined, so a typo never replaces
// a working network. The restart then boots the normal STA path.
static void provision(const improv_rpc_t *rpc)
{
    char ssid[33];
    char password[65];
    if (!improv_parse_wifi_settings(rpc, ssid, sizeof(ssid), password, sizeof(password))) {
        send_error(IMPROV_ERROR_INVALID_RPC);
        return;
    }
    send_state(IMPROV_STATE_PROVISIONING);
    if (net_wifi_try(ssid, password, JOIN_TIMEOUT_MS) != ESP_OK) {
        memset(password, 0, sizeof(password));
        send_error(IMPROV_ERROR_UNABLE_TO_CONNECT);
        send_state(IMPROV_STATE_READY);
        return;
    }

    config_t cfg;
    config_store_load(&cfg);
    memset(&cfg.wifi, 0, sizeof(cfg.wifi));
    strlcpy(cfg.wifi.ssid, ssid, sizeof(cfg.wifi.ssid));
    strlcpy(cfg.wifi.password, password, sizeof(cfg.wifi.password));
    memset(password, 0, sizeof(password));
    esp_err_t err = config_store_save(&cfg);
    memset(&cfg.wifi, 0, sizeof(cfg.wifi));
    if (err != ESP_OK) {
        send_error(IMPROV_ERROR_UNKNOWN);
        return;
    }

    char url[32] = "";
    char ip[16];
    if (net_wifi_connected(ip, sizeof(ip))) {
        snprintf(url, sizeof(url), "http://%s/", ip);
    }
    const char *strings[] = { url };
    send_state(IMPROV_STATE_PROVISIONED);
    send_result(IMPROV_CMD_WIFI_SETTINGS, strings, url[0] != '\0' ? 1 : 0);
    ESP_LOGI(TAG, "WiFi saved, restarting");
    xTaskCreate(restart_task, "improv_restart", 2048, NULL, 5, NULL);
}

static void handle_rpc(const improv_rpc_t *rpc)
{
    switch (rpc->command) {
    case IMPROV_CMD_WIFI_SETTINGS:
        provision(rpc);
        break;
    case IMPROV_CMD_GET_CURRENT_STATE:
        send_current_state();
        break;
    case IMPROV_CMD_GET_DEVICE_INFO: {
        const char *strings[] = { "esp32-s3-meter", esp_app_get_description()->version, "ESP32-S3", s_device_name };
        send_result(IMPROV_CMD_GET_DEVICE_INFO, strings, 4);
        break;
    }
    case IMPROV_CMD_GET_WIFI_NETWORKS:
        send_networks();
        break;
    default:
        send_error(IMPROV_ERROR_UNKNOWN_RPC);
        break;
    }
}

static void improv_task(void *arg)
{
    (void)arg;
    improv_parser_t parser;
    improv_parser_reset(&parser);
    uint8_t buf[64];
    while (1) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            improv_packet_t packet;
            if (!improv_parser_feed(&parser, buf[i], &packet)) {
                continue;
            }
            improv_rpc_t rpc;
            if (improv_parse_rpc(&packet, &rpc)) {
                handle_rpc(&rpc);
            } else if (packet.type == IMPROV_TYPE_RPC) {
                send_error(IMPROV_ERROR_INVALID_RPC);
            }
        }
    }
}

esp_err_t improv_start(const char *device_name)
{
    strlcpy(s_device_name, device_name, sizeof(s_device_name));
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    config.tx_buffer_size = 1024;
    esp_err_t err = usb_serial_jtag_driver_install(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB-Serial/JTAG driver install failed: %s", esp_err_to_name(err));
        return err;
    }
    // Console output goes through the driver too, so log lines and Improv
    // packets never interleave mid-write.
    usb_serial_jtag_vfs_use_driver();
    return xTaskCreate(improv_task, "improv", TASK_STACK_SIZE, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
