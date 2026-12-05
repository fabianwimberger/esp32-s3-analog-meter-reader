#pragma once

#include <stdbool.h>

// Seeed XIAO ESP32-S3 Sense pin map.
// Camera pins verified against espressif/arduino-esp32's CAMERA_MODEL_XIAO_ESP32S3
// definition; SD/mic pins from Seeed's pin-multiplexing documentation.

// Onboard user LED. Active-low: driving the pin low turns it on.
#define BOARD_LED_GPIO       21
#define BOARD_LED_ACTIVE_LOW 1

// Camera module (24-pin FPC connector, shared by OV2640/OV3660/OV5640).
#define BOARD_CAM_PWDN_GPIO   (-1)
#define BOARD_CAM_RESET_GPIO  (-1)
#define BOARD_CAM_XCLK_GPIO   10
#define BOARD_CAM_SIOD_GPIO   40
#define BOARD_CAM_SIOC_GPIO   39
#define BOARD_CAM_Y9_GPIO     48
#define BOARD_CAM_Y8_GPIO     11
#define BOARD_CAM_Y7_GPIO     12
#define BOARD_CAM_Y6_GPIO     14
#define BOARD_CAM_Y5_GPIO     16
#define BOARD_CAM_Y4_GPIO     18
#define BOARD_CAM_Y3_GPIO     17
#define BOARD_CAM_Y2_GPIO     15
#define BOARD_CAM_VSYNC_GPIO  38
#define BOARD_CAM_HREF_GPIO   47
#define BOARD_CAM_PCLK_GPIO   13

// Onboard microSD (SDMMC 1-bit mode). Shares GPIO7/GPIO8 with the PDM mic;
// only one of the two can be wired up at a time on this board revision
// without cutting the J1/J2 solder jumpers on the Sense expansion board.
#define BOARD_SD_CLK_GPIO 7
#define BOARD_SD_CMD_GPIO 9
#define BOARD_SD_D0_GPIO  8

// External I2C bus (optional RTC, display, etc.) on the XIAO's standard
// SDA/SCL edge pins (silkscreen D4/D5) -- free of the camera/SD/mic
// GPIOs above, confirmed against Seeed's own pin-multiplexing docs.
#define BOARD_I2C_SDA_GPIO 5
#define BOARD_I2C_SCL_GPIO 6

// Illumination LEDs on edge pins D0, D1 and D3, on while the camera is powered.
// D2 (GPIO3) stays spare: it is a strapping pin. LEDs with a built-in
// resistor (3-6V types, under ~20mA at 3.3V) connect directly; bare or
// 5V-driven LEDs need a logic-level MOSFET (see docs/hardware.md).
#define BOARD_LIGHT_COUNT 3
#define BOARD_LIGHT_GPIOS { 1, 2, 4 }

void board_led_init(void);
void board_led_set(bool on);
