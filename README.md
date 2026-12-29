# esp32-s3-analog-meter-reader

[![CI](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml/badge.svg)](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

**Documentation:** [https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/) — built with Zensical from [`firmware/docs/`](firmware/docs/) and deployed to GitHub Pages from `main`.

![Overview page showing a live water meter reading with 5 digit wheels and 4 analog dials](firmware/docs/images/overview.png)

On-device analog and digital utility meter reader for the ESP32-S3, using small int8 CNNs trained on procedurally generated meter data and publishing straight to MQTT and Home Assistant.

## Background

This project is inspired by [AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device), which proved that a cheap ESP32 camera can read mechanical utility meters locally over MQTT. `esp32-s3-analog-meter-reader` is a clean-room rewrite built around a different set of trade-offs:

- **ESP32-S3 native.** Built on ESP-IDF v6.1 for the [Seeed XIAO ESP32-S3 Sense](https://www.seeedstudio.com/XIAO-ESP32S3-Sense-p-5639.html) and its OV3660 camera. A matching 3D-printable [analog meter holder](https://3d.fabianwimberger.at/analog-meter-holder/) takes the board and three illumination LEDs.
- **No SD card.** Settings live in NVS, the web UI is embedded in firmware, and the digit and dial `.tflite` models stream into a dedicated flash partition over HTTP.
- **Generated training data.** Both shipped int8 models (`gendigits` and `gendials4`) train purely on procedurally rendered digit wheels and analog dials, so the repository carries no collected real-meter photos.
- **Standalone MQTT operation.** Reads publish every 60 seconds to MQTT with Home Assistant autodiscovery, with no TFTP server or companion host required (TFTP image archiving is optional and off by default).
- **Strong copyleft.** Licensed under GNU GPL v3 or later.

## Features

- **OV3660 low-light tuning** — long night-mode integration instead of high gain, light denoise, and native sensor zoom (`2×` crops the 2048×1536 sensor to 1024×768 with no upscaling)
- **Instant, non-blocking Overview** — the web UI opens directly on Overview once configured, serves the cached last frame from PSRAM without waking the camera, and keeps `/status` non-blocking during periodic reads
- **Camera sleeps between reads** — powered only for the 60-second read cycle or while the setup live view is open
- **Multi-window meters** — up to 16 digit and dial windows with bilinear rotation, firmware-exact `stb_image_resize2` resampling, optical dial-scale calibration, and decimal precision matching the configured dial count
- **On-device int8 inference** — `esp-tflite-micro` running separate digit (11-class `0`–`9` + `N`) and dial (sin/cos needle angle) models side by side
- **Plausibility post-processing** — rollover consistency check, max-rate and negative-rate gates, and jitter damping against the last accepted reading stored in NVS
- **Standalone MQTT and Home Assistant discovery** — publishes `watermeter/...` topics and 17 Home Assistant entities with `device_class`, `state_class`, and unit derived from the selected meter type
- **Optional TFTP archiving** — off by default; when enabled, uploads full frames and native window crops to a LAN TFTP server
- **USB provisioning and OTA updates** — Improv Serial WiFi setup via `firmware/tools/provision.py` or the browser installer, two-slot OTA with automatic rollback, and optional HTTP Basic auth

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

# 3. Provision WiFi over USB (or join the esp32-s3-meter-<mac> setup AP at http://192.168.4.1/)
python tools/provision.py --port /dev/ttyACM0
```

Once connected, open `http://<device-ip>/`:

1. **Upload models** (Connect → Maintenance mode → Model update): upload [gendigits_0005_s2_q.tflite](models/models/digits/output/gendigits_0005_s2_q.tflite) into the **digit** slot and [gendials4_s2_q.tflite](models/models/dials/output/gendials4_s2_q.tflite) into the **analog** slot.
2. **Aim, rotate, and zoom** (Step 1): toggle LEDs to check glare, rotate/mirror until upright, and raise **Sensor zoom** so only the digits and dials fill the frame (`2×` works well on typical water meters).
3. **Mark digits and dials** (Steps 2–3): draw a box around each digit wheel and each analog dial, set each dial's scale optically with **Add point**, then verify with **Test read** (Step 4).

   ![Setup wizard marking digit wheels and analog dials at 2x sensor zoom](firmware/docs/images/setup-digits.png)

4. **Enable MQTT** (Step 6): enter your MQTT broker host/port, pick the meter type, leave TFTP disabled for standalone operation, and save. Opening `http://<device-ip>/` afterwards lands directly on **Overview**.

   ![Connect page with standalone MQTT enabled and optional TFTP disabled](firmware/docs/images/connect-mqtt.png)

To regenerate the synthetic datasets and retrain the models on a GPU:

```bash
cd esp32-s3-analog-meter-reader/models
python -m venv .venv
.venv/bin/pip install -e ".[dev]"

.venv/bin/python scripts/generate_digits.py --out ../datasets/digits/generated
.venv/bin/python scripts/train_gendigits.py
.venv/bin/python scripts/render_dials_v2.py --out ../datasets/dials/generated
.venv/bin/python scripts/train_gendials_v2.py
```

## How It Works

```
OV3660 Camera -> Rotate/Mirror -> Crop & Resize (stb) -> TFLite Micro (int8) -> Compose & Post-process -> MQTT / HA
                                                                                                       \-> TFTP (optional)
```

| Directory | Contents |
| --- | --- |
| [`firmware/`](firmware/) | ESP-IDF firmware, embedded web UI, host unit tests, and Zensical documentation |
| [`models/`](models/) | Procedural digit/dial renderers, PyTorch training and int8 TFLite export, shipped `.tflite` models |

## Configuration

| Option | Default | Description |
| --- | --- | --- |
| `BOARD` (CMake) | `xiao_s3_sense` | Board pinout directory under `firmware/boards/` |
| `IDF_TARGET` | `esp32s3` | Target chip set via `idf.py set-target esp32s3` |
| Sensor zoom | `1×` | Native 4:3 sensor crop (`1×`, `1.28×`, `2×`, `2.56×`, `3.2×`, `6.4×`); `2×` recommended when the meter fills half the frame |
| MQTT | Disabled | Broker host/port, optional credentials, meter type (`water`, `gas`, `energy`, `power`, `none`), optional unit override |
| TFTP | Disabled | Optional LAN UDP image upload of full frames and window crops |
| HTTP Auth | Disabled | Optional HTTP Basic auth (`admin` + 8–63 char password, SHA-256 stored in NVS) |

Full endpoint and setting reference: [firmware/docs/configuration.md](firmware/docs/configuration.md).

## License

GNU General Public License v3.0 or later (with a Section 7 linking exception for Espressif's prebuilt `esp_new_jpeg` library) — see [LICENSE](LICENSE).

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
