# ESP32-S3 Analog Meter Reader

[![CI](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml/badge.svg)](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

Reads the digit wheels and dials of a utility meter on an ESP32-S3 camera board and sends the value to MQTT and Home Assistant.

**[Documentation](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/)** · [Web installer](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/install/) · [Releases](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/releases)

<img src="firmware/docs/images/demo.gif" width="100%" alt="Web UI of the device: digit wheels and dials are marked on the meter picture, a test read and the MQTT settings follow, then the Overview shows 42.7316">

The picture shows an example meter image.

> [!WARNING]
> The web UI has no login until you [set a password](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/configuration/#security).

## Quick Start

You need a [Seeed XIAO ESP32-S3 Sense](https://www.seeedstudio.com/XIAO-ESP32S3-Sense-p-5639.html) with the OV3660 camera.

1. Flash it with the [web installer](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/install/) (Chrome or Edge on a desktop) and enter your WiFi.
2. Open `http://<device-ip>/`, turn on maintenance mode and upload the [digit](models/models/digits/output/gendigits_0005_s2_q.tflite) and [analog](models/models/dials/output/gendials4_s2_q.tflite) models.
3. Mark the digits and dials, then enable MQTT.

[Installation](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/getting-started/) also covers building from source.

## How It Works

```mermaid
flowchart LR
  M([Meter]):::ext --> C[Camera<br/>cut windows]
  C --> N[CNNs<br/>digits, dials]
  N --> P[Compose<br/>and filter]
  P --> H([MQTT]):::out
  classDef default fill:#868d8614,stroke:#868d86
  classDef ext stroke:#868d86,stroke-dasharray:4 3
  classDef out fill:#2f98b566,stroke:#2f98b5
```

The device reads every 60 seconds and Home Assistant discovers it as a sensor. `firmware/` holds the [firmware](firmware/README.md), `models/` the [renderers, training and export](models/README.md).

## License

[GPL-3.0-or-later](LICENSE), with a Section 7 linking exception for Espressif's `esp_new_jpeg`. Third-party components are listed under [Licenses](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/project/licenses/).
