#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure;
} net_wifi_network_t;

// Open setup AP at 192.168.4.1 (ESP-IDF's default AP gateway). The STA
// interface runs alongside, unconnected, so the setup page and Improv can
// scan and test credentials. ssid should be unique per device (e.g. MAC
// suffix) so several unconfigured meters don't collide. Also the fallback
// after a failed STA start: the stack is reused, only the mode changes.
esp_err_t net_wifi_start_ap(const char *ssid);

// DHCP hostname of the STA interface (DNS name on the LAN). Call before
// starting STA/AP so the first DHCP request already carries it; an
// empty or NULL name keeps the current one (default "watermeter").
void net_wifi_set_hostname(const char *hostname);

// Starts STA without waiting. It reconnects on every disconnect for as
// long as it runs -- before the first connection and after any later
// drop -- so a router reboot never strands the device.
esp_err_t net_wifi_start_sta(const char *ssid, const char *password);

// Waits up to timeout_ms for the STA to hold an IP.
bool net_wifi_wait_connected(uint32_t timeout_ms);

// True while the STA holds an IP, written to `ip` (may be NULL).
bool net_wifi_connected(char *ip, size_t ip_len);

// Visible networks, strongest first, one entry per SSID; hidden ones are
// skipped. Blocks for the scan (~2s). 0 when scanning isn't possible,
// e.g. while the STA is still trying to connect.
int net_wifi_scan(net_wifi_network_t *out, int max);

// Joins `ssid` in place of the current STA network and keeps it on
// success. On failure the previous STA settings are restored.
esp_err_t net_wifi_try(const char *ssid, const char *password, uint32_t timeout_ms);

// Stations currently associated with the setup AP.
int net_wifi_ap_station_count(void);

// Signal strength of the current STA link in dBm; 0 while there is no
// association.
int net_wifi_rssi(void);

// Hostname of the STA interface (false when it has none yet).
bool net_wifi_hostname(char *out, size_t out_len);
