#include "rtc_pcf8563.h"

#include "board.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "rtc_pcf8563";

#define PCF8563_ADDR 0x51
#define REG_SECONDS 0x02

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static bool s_present;

static uint8_t bcd_to_dec(uint8_t bcd)
{
    return (uint8_t)((bcd & 0x0F) + ((bcd >> 4) * 10));
}

static uint8_t dec_to_bcd(uint8_t dec)
{
    return (uint8_t)((dec % 10) | ((dec / 10) << 4));
}

esp_err_t rtc_pcf8563_init(void)
{
    i2c_master_bus_config_t bus_config = {
        .i2c_port = -1,
        .sda_io_num = BOARD_I2C_SDA_GPIO,
        .scl_io_num = BOARD_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_config, &s_bus);
    if (err != ESP_OK) {
        return err;
    }

    err = i2c_master_probe(s_bus, PCF8563_ADDR, 100);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "no RTC found on the I2C bus (this is optional hardware)");
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PCF8563_ADDR,
        .scl_speed_hz = 100000,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_config, &s_dev);
    if (err != ESP_OK) {
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
        return err;
    }

    s_present = true;
    ESP_LOGI(TAG, "PCF8563 RTC found");
    return ESP_OK;
}

bool rtc_pcf8563_is_present(void)
{
    return s_present;
}

esp_err_t rtc_pcf8563_get_time(struct tm *out)
{
    if (!s_present) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t reg = REG_SECONDS;
    uint8_t data[7];
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, data, sizeof(data), 100);
    if (err != ESP_OK) {
        return err;
    }

    if (data[0] & 0x80) {
        ESP_LOGW(TAG, "RTC lost backup power since it was last set (VL flag) -- time is not trustworthy");
        return ESP_ERR_INVALID_RESPONSE;
    }

    out->tm_sec = bcd_to_dec(data[0] & 0x7F);
    out->tm_min = bcd_to_dec(data[1] & 0x7F);
    out->tm_hour = bcd_to_dec(data[2] & 0x3F);
    out->tm_mday = bcd_to_dec(data[3] & 0x3F);
    out->tm_wday = data[4] & 0x07;
    out->tm_mon = bcd_to_dec(data[5] & 0x1F) - 1; // struct tm: 0-11
    out->tm_year = bcd_to_dec(data[6]) + 100;     // struct tm: years since 1900, assumes 20xx
    out->tm_isdst = 0;
    return ESP_OK;
}

esp_err_t rtc_pcf8563_set_time(const struct tm *tm)
{
    if (!s_present) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t buf[8] = {
        REG_SECONDS,
        dec_to_bcd((uint8_t)tm->tm_sec),
        dec_to_bcd((uint8_t)tm->tm_min),
        dec_to_bcd((uint8_t)tm->tm_hour),
        dec_to_bcd((uint8_t)tm->tm_mday),
        (uint8_t)(tm->tm_wday & 0x07),
        dec_to_bcd((uint8_t)(tm->tm_mon + 1)),
        dec_to_bcd((uint8_t)(tm->tm_year % 100)),
    };
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
}
