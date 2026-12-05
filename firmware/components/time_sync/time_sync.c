#include "time_sync.h"

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"

#include "rtc_pcf8563.h"

static const char *TAG = "time_sync";

static void sync_notification_cb(struct timeval *tv)
{
    (void)tv;
    ESP_LOGI(TAG, "system time synced via SNTP");

    if (rtc_pcf8563_is_present()) {
        time_t now = time(NULL);
        struct tm tm_now;
        gmtime_r(&now, &tm_now);
        if (rtc_pcf8563_set_time(&tm_now) == ESP_OK) {
            ESP_LOGI(TAG, "RTC updated from SNTP time");
        }
    }
}

void time_sync_start(void)
{
    setenv("TZ", "UTC0", 1);
    tzset();

    if (rtc_pcf8563_init() == ESP_OK) {
        struct tm rtc_time;
        if (rtc_pcf8563_get_time(&rtc_time) == ESP_OK) {
            struct timeval tv = { .tv_sec = mktime(&rtc_time) };
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "system time seeded from RTC while SNTP syncs");
        }
    }

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    config.sync_cb = sync_notification_cb;
    esp_netif_sntp_init(&config);
    esp_netif_sntp_start();
}
