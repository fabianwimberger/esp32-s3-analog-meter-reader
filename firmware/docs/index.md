---
icon: lucide/house
---

# esp32-s3-meter

Reads analog and digital utility meters on-device with an ESP32-S3
camera and a small CNN — no cloud, no app.

## Why this exists

This project is inspired by
[AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device)
by jomjol and its community, who proved the idea: an ESP32-CAM
photographs a meter, a tiny neural net reads the digits or needle, and
the result goes out over MQTT. It runs on thousands of meters, and much
of this firmware's behavior (the post-processing rules, the sin/cos
needle encoding, refocusing the stock lens) follows what that project
worked out first.

`esp32-s3-analog-meter-reader` is a clean-room rewrite for the ESP32-S3, where upstream
targets the classic ESP32 and keeps its S3 support in a test branch. It
runs on the
[Seeed XIAO ESP32-S3 Sense](https://www.seeedstudio.com/XIAO-ESP32S3-Sense-p-5639.html)
as bought, needs no SD card, and is GPL-3.0-or-later licensed where upstream
uses a non-commercial license. A matching 3D-printed
[meter holder](https://3d.fabianwimberger.at/analog-meter-holder/) takes
the board and three LEDs.

## What it does

- Drives the Sense's OV3660 camera with long night-mode exposure
  instead of gain, and a lossless sensor zoom for small meters.
- Runs a small CNN entirely on-device to read each marked digit or dial.
  Images leave the device only through the live view, or TFTP upload
  when you enable it.
- Publishes readings to MQTT with Home Assistant autodiscovery, so the
  device just shows up as a sensor.
- Optionally uploads the full frame plus every ROI crop to a TFTP server
  after every reading, and keeps time across reboots with an optional RTC.

See [Getting Started](getting-started.md) to build and flash it, or
[Architecture](architecture.md) for how it's actually put together.
