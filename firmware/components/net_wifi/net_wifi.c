#include "net_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

static const char *TAG = "net_wifi";

#define CONNECTED_BIT BIT0
// A disconnect while no reconnect is wanted, i.e. a failed trial.
#define FAILED_BIT BIT1
// Attempts per net_wifi_try: a single handshake can fail transiently.
#define TRY_ATTEMPTS 3

static EventGroupHandle_t s_events;
// Reconnect on every STA disconnect while set; cleared for the setup AP
// and while net_wifi_try tests credentials.
static volatile bool s_sta_reconnect;
static char s_ip[16];
static esp_netif_t *s_sta_netif;
// DHCP hostname applied when the STA interface is created; the default
// is the name of the device this firmware replaces.
static char s_hostname[32] = "watermeter";

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_sta_reconnect) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_events, CONNECTED_BIT);
        s_ip[0] = '\0';
        if (s_sta_reconnect) {
            // No retry cap: after a router reboot or outage the meter has
            // to come back on its own, however long that takes. Each
            // attempt's scan paces the loop.
            const wifi_event_sta_disconnected_t *event = data;
            ESP_LOGW(TAG, "disconnected (reason %d), reconnecting", event->reason);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_events, FAILED_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "got IP: %s", s_ip);
        xEventGroupSetBits(s_events, CONNECTED_BIT);
    }
}

// Both interfaces exist from the start, so switching between setup AP
// and STA only changes the WiFi mode.
static void init_once(void)
{
    if (s_events != NULL) {
        return;
    }
    s_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    // The device it replaces answered to "watermeter", so DHCP, DNS and
    // the Hostname entity keep pointing at the same thing by default; a
    // configured device name (net_wifi_set_hostname) overrides it.
    // IDF's default is "espressif", which is no use on this network.
    esp_netif_set_hostname(s_sta_netif, s_hostname);

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL));
}

esp_err_t net_wifi_start_ap(const char *ssid)
{
    init_once();
    s_sta_reconnect = false;
    esp_wifi_stop();

    wifi_config_t config = { 0 };
    strlcpy((char *)config.ap.ssid, ssid, sizeof(config.ap.ssid));
    config.ap.ssid_len = strlen(ssid);
    config.ap.channel = 1;
    config.ap.max_connection = 4;
    config.ap.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "setup AP \"%s\" started, connect and visit http://192.168.4.1/", ssid);
    return ESP_OK;
}

esp_err_t net_wifi_start_sta(const char *ssid, const char *password)
{
    if (ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    init_once();

    wifi_config_t config = { 0 };
    strlcpy((char *)config.sta.ssid, ssid, sizeof(config.sta.ssid));
    strlcpy((char *)config.sta.password, password, sizeof(config.sta.password));
    s_sta_reconnect = true;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "connecting to \"%s\"", ssid);
    return ESP_OK;
}

bool net_wifi_wait_connected(uint32_t timeout_ms)
{
    EventBits_t bits = xEventGroupWaitBits(s_events, CONNECTED_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    return (bits & CONNECTED_BIT) != 0;
}

bool net_wifi_connected(char *ip, size_t ip_len)
{
    bool connected = s_events != NULL && (xEventGroupGetBits(s_events) & CONNECTED_BIT) != 0;
    if (connected && ip != NULL) {
        strlcpy(ip, s_ip, ip_len);
    }
    return connected;
}

int net_wifi_scan(net_wifi_network_t *out, int max)
{
    if (s_events == NULL || esp_wifi_scan_start(NULL, true) != ESP_OK) {
        return 0;
    }
    uint16_t found = 0;
    esp_wifi_scan_get_ap_num(&found);
    wifi_ap_record_t *records = found > 0 ? calloc(found, sizeof(*records)) : NULL;
    if (records == NULL) {
        esp_wifi_clear_ap_list();
        return 0;
    }
    esp_wifi_scan_get_ap_records(&found, records);

    // Records come strongest first, so the first of each SSID is its best.
    int count = 0;
    for (int i = 0; i < found && count < max; i++) {
        const char *ssid = (const char *)records[i].ssid;
        bool seen = ssid[0] == '\0';
        for (int j = 0; j < count && !seen; j++) {
            seen = strcmp(out[j].ssid, ssid) == 0;
        }
        if (!seen) {
            strlcpy(out[count].ssid, ssid, sizeof(out[count].ssid));
            out[count].rssi = records[i].rssi;
            out[count].secure = records[i].authmode != WIFI_AUTH_OPEN;
            count++;
        }
    }
    free(records);
    return count;
}

esp_err_t net_wifi_try(const char *ssid, const char *password, uint32_t timeout_ms)
{
    if (s_events == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    wifi_config_t previous;
    esp_wifi_get_config(WIFI_IF_STA, &previous);
    bool previous_reconnect = s_sta_reconnect;

    s_sta_reconnect = false;
    esp_wifi_disconnect();
    // Let the old link's disconnect event land before the trial starts.
    vTaskDelay(pdMS_TO_TICKS(200));

    wifi_config_t config = { 0 };
    strlcpy((char *)config.sta.ssid, ssid, sizeof(config.sta.ssid));
    strlcpy((char *)config.sta.password, password, sizeof(config.sta.password));
    esp_wifi_set_config(WIFI_IF_STA, &config);

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    for (int attempt = 0; attempt < TRY_ATTEMPTS; attempt++) {
        TickType_t now = xTaskGetTickCount();
        if (now >= deadline) {
            break;
        }
        xEventGroupClearBits(s_events, CONNECTED_BIT | FAILED_BIT);
        esp_wifi_connect();
        EventBits_t bits = xEventGroupWaitBits(s_events, CONNECTED_BIT | FAILED_BIT, pdFALSE, pdFALSE, deadline - now);
        if (bits & CONNECTED_BIT) {
            s_sta_reconnect = true;
            ESP_LOGI(TAG, "joined \"%s\"", ssid);
            return ESP_OK;
        }
    }

    ESP_LOGW(TAG, "could not join \"%s\", keeping the previous settings", ssid);
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &previous);
    s_sta_reconnect = previous_reconnect;
    if (previous_reconnect) {
        esp_wifi_connect();
    }
    return ESP_FAIL;
}

int net_wifi_ap_station_count(void)
{
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK) {
        return 0;
    }
    return list.num;
}

int net_wifi_rssi(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
}

void net_wifi_set_hostname(const char *hostname)
{
    if (hostname == NULL || hostname[0] == '\0') {
        return;
    }
    strlcpy(s_hostname, hostname, sizeof(s_hostname));
    if (s_sta_netif != NULL) {
        esp_netif_set_hostname(s_sta_netif, s_hostname);
    }
}

bool net_wifi_hostname(char *out, size_t out_len)
{
    if (s_sta_netif == NULL || out == NULL || out_len == 0) {
        return false;
    }
    const char *hostname = NULL;
    if (esp_netif_get_hostname(s_sta_netif, &hostname) != ESP_OK || hostname == NULL || hostname[0] == '\0') {
        return false;
    }
    strlcpy(out, hostname, out_len);
    return true;
}
