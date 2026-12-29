# esp32-s3-analog-meter-reader

[![CI](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml/badge.svg)](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

On-device analog and digital utility meter reader for the ESP32-S3, running
small int8 CNNs with no SD card and publishing straight to MQTT and Home
Assistant. [Documentation](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/)
· [Web installer](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/install/)
(flash from your browser, no toolchain needed).

![Overview page showing a live water meter reading with 5 digit wheels and 4 analog dials](firmware/docs/images/overview.png)

## Features

- **On-device int8 inference** — separate digit (`0`–`9` + `N`) and analog (needle angle) models, uploaded into their own flash slots
- **Multi-window meters** — up to 16 digit and dial windows with rotation, sensor zoom, optical dial-scale calibration and plausibility post-processing
- **Standalone MQTT** — publishes every 60 seconds with Home Assistant autodiscovery, matching the `watermeter` device and its 17 entities
- **Optional TFTP archiving** — off by default; uploads full frames and native window crops to a LAN server
- **USB provisioning and OTA** — Improv Serial WiFi setup, two-slot OTA with automatic rollback, and optional HTTP Basic auth

## Quick Start

```bash
# 1. Install ESP-IDF v6.1.1 (one-time)
git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
~/esp/esp-idf/install.sh esp32s3
. ~/esp/esp-idf/export.sh

# 2. Build and flash the firmware (default board: xiao_s3_sense)
git clone https://github.com/fabianwimberger/esp32-s3-analog-meter-reader.git
cd esp32-s3-analog-meter-reader/firmware
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor

# 3. Provision WiFi over USB (or join esp32-s3-meter-<mac> at http://192.168.4.1/)
python tools/provision.py --port /dev/ttyACM0
```

Then open `http://<device-ip>/`, upload the shipped
[digit](models/models/digits/output/gendigits_0005_s2_q.tflite) and
[analog](models/models/dials/output/gendials4_s2_q.tflite) models, and follow
the setup wizard. See
[Getting Started](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/getting-started/)
for the full walkthrough and
[Configuration](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/configuration/)
for every endpoint and setting.

## How It Works

```
OV3660 Camera -> Rotate/Mirror -> Crop & Resize (stb) -> TFLite Micro (int8) -> Compose & Post-process -> MQTT / HA
                                                                                                       \-> TFTP (optional)
```

The `firmware/` directory holds the ESP-IDF firmware, embedded web UI and host
unit tests. The `models/` directory holds the procedural renderers, PyTorch
training and int8 TFLite export; see [models/README.md](models/README.md).

## License

GNU General Public License v3.0 or later (with a Section 7 linking exception
for Espressif's prebuilt `esp_new_jpeg` library) — see [LICENSE](LICENSE).

### Third-Party Licenses

| Component | License | Source |
| --- | --- | --- |
| ESP-IDF | Apache-2.0 | https://github.com/espressif/esp-idf |
| esp32-camera | Apache-2.0 | https://github.com/espressif/esp32-camera |
| esp-tflite-micro | Apache-2.0 | https://github.com/espressif/esp-tflite-micro |
| esp-nn | Apache-2.0 | https://github.com/espressif/esp-nn |
| esp-mqtt | Apache-2.0 | https://github.com/espressif/esp-mqtt |
| cJSON | MIT | https://github.com/DaveGamble/cJSON |
| esp_new_jpeg | Espressif MIT (Espressif chips only) | https://components.espressif.com/components/espressif/esp_new_jpeg |
| stb_image_resize2 v2.18 | MIT / Public Domain | https://github.com/nothings/stb |
| PyTorch / litert-torch | BSD-3-Clause / Apache-2.0 | https://pytorch.org / https://github.com/google-ai-edge/litert-torch |
