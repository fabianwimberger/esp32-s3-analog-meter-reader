#pragma once

// Starts SNTP time sync in the background (call once STA WiFi is
// connected). If a PCF8563 RTC is present on the board's I2C bus, seeds
// system time from it immediately, so there's a roughly-correct clock
// even before SNTP responds -- or if it never does, e.g. a basement
// install with WiFi but no route to the internet. Once SNTP does sync,
// writes the corrected time back to the RTC so it stays accurate across
// reboots without a network. Without an RTC present, system time is
// simply wrong (1970 epoch) until SNTP succeeds, same as any ESP32.
void time_sync_start(void);
