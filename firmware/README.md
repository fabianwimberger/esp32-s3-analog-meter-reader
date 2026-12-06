![build](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/actions/workflows/build.yml/badge.svg)
![license](https://img.shields.io/badge/license-GPLv3-blue.svg)

# esp32-s3-meter

Reads analog and digital utility meters on-device with an ESP32-S3 camera
and small CNNs — no cloud, no app.

**[Docs](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/) ·
[Web installer](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/install/)
(flash from your browser, no toolchain needed)**

## Background

This project is inspired by
[AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device)
by jomjol and its community. They proved the idea: an ESP32-CAM
photographs a meter, a tiny neural net reads the digits and needles, and
the result goes to MQTT, InfluxDB or Home Assistant. It runs on thousands
of meters, and much of this firmware's behavior (the post-processing
rules, the sin/cos needle encoding, refocusing the stock lens) follows
what that project worked out first.

`esp32-s3-meter` is a clean-room rewrite, not a fork, with different
goals:

- **ESP32-S3 first.** Upstream targets the classic ESP32; its S3 support
  lives in a test branch.
- **Off-the-shelf hardware.** The [Seeed XIAO ESP32-S3 Sense](https://www.seeedstudio.com/XIAO-ESP32S3-Sense-p-5639.html)
  with its OV3660 camera, as bought, no SD card (upstream needs one to
  boot). A matching 3D-printed
  [meter holder](https://3d.fabianwimberger.at/analog-meter-holder/)
  takes the board and three LEDs.
- **Strong copyleft.** GPL-3.0-or-later, where upstream uses a non-commercial license.

## Features

- **Tuned for the OV3660** — long night-mode exposure instead of gain,
  light denoise, and a lossless sensor zoom for small meters.
- **Camera sleeps between reads** — powered only for a reading or while
  the live view is open, so the sensor stays cool.
- **Illumination LEDs** — three LEDs, lit only while the camera is.
- **Multi-window meters** — up to 16 free-sized digit and dial windows,
  combined into one reading, with a live view to draw them on.
- **Firmware-exact preprocessing** — rotation resamples
  bilinearly, and windows are resized with stb_image_resize2's
  Mitchell/Catmull-Rom filters, which the models are trained against.
- **Needle angle, not dial value** — analog models return the pointer
  angle; each dial's scale (start/end angle and value, direction) turns
  it into a reading, so one model covers utility dials and gauges.
- **Last-value plausibility** — the rollover check stops a higher digit
  stepping up before the one below crossed 9→0, and a max-change/negative-
  rate gate rejects implausible jumps. Only the last accepted reading is
  kept, in NVS.
- **Board HAL** — pin maps live in `boards/<name>/`, selected at build time;
  adding a board never touches pipeline code.
- **No SD card needed** — config lives in NVS, the web UI is
  embedded in the firmware image.
- **On-device inference** — `esp-tflite-micro`, a digit and an analog
  model side by side; model type inferred from the model's own shape.
- **MQTT with Home Assistant autodiscovery** — publishes the flat
  `watermeter/…` topics and `unique_id`s of an AI-on-the-edge digitizer,
  so an existing HA install keeps its device and entities; one "meter
  type" picks the device class and cumulative (`total_increasing`)
  statistics for the reading.
- **TFTP image upload** — full frame + every window's native crop as
  JPEGs after every reading, kept on a server as a store for later use.
- **Optional auth** — HTTP Basic + SHA-256, off by default; set or clear a
  password from the setup page or the Connect page, so the UI can stay open
  on a trusted LAN.
- **WiFi setup over USB** — Improv Serial: the web installer asks for
  WiFi right after flashing, `tools/provision.py` does it from a
  terminal, and credentials are tested before they are saved.
- **Recovers on its own** — WiFi reconnects indefinitely, and a router
  that comes back late after a power cut doesn't strand the device in
  setup mode.
- **Offline-friendly clock** — SNTP by default, with an optional PCF8563
  RTC fallback for basement installs with no route to the internet.
- **Model update over the web UI** — a new `.tflite` is streamed into
  its flash slot; a model that fails to load is reported and skipped
  instead of bricking.

See [ARCHITECTURE.md](ARCHITECTURE.md) for the full stack and roadmap, or
the [docs site](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/) for
setup and configuration walkthroughs.

## Quick Start

```bash
# One-time: install the ESP-IDF v6.1.1 toolchain
git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
~/esp/esp-idf/install.sh esp32s3
. ~/esp/esp-idf/export.sh

# Build and flash (default board: xiao_s3_sense)
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
# After this first serial flash, firmware updates go over the network:
# the setup UI's Connect page takes a .bin and writes the spare slot,
# with rollback if it fails to boot.

# First boot: set WiFi over USB (asks for the password, tests it first)
python tools/provision.py --port /dev/ttyACM0
# ...or join the open AP esp32-s3-meter-<macsuffix> and visit
# http://192.168.4.1/ (network list + optional admin password).

# Then, from your network (user "admin"):
curl -u admin:<password> http://<device-ip>/info      # sensor + models
curl -u admin:<password> http://<device-ip>/capture -o snapshot.jpg
curl -u admin:<password> http://<device-ip>/classify  # current reading
# http://<device-ip>/ in a browser: live view, rotation, reading
# windows, LEDs, MQTT (HA autodiscovery, publishes
# every 60s), TFTP image upload, model upload. A PCF8563 RTC on
# GPIO5/6 is auto-detected, nothing to configure.

# Host unit tests (no board needed)
cd test/host
idf.py --preview set-target linux
idf.py build
./run.sh
```

## How It Works

```
Camera -> Rotate/Align -> Resize -> Classify -> Compose -> Publish/Upload
                                                               |
                                                          MQTT / TFTP
```

## Configuration

| Build option | Default | Description |
|---|---|---|
| `BOARD` (CMake cache var) | `xiao_s3_sense` | Board directory under `boards/` to build against |
| `IDF_TARGET` | `esp32s3` | Set via `idf.py set-target esp32s3` |

Runtime configuration (WiFi, password, rotation, reading windows,
LEDs, MQTT, TFTP) is set through the device web UI — see
Quick Start and the [configuration docs](docs/configuration.md).

## License

GNU GPL v3 or later (with a Section 7 linking exception for `esp_new_jpeg`) — see [LICENSE](LICENSE).

### Third-Party Licenses

| Component | License | Source |
|---|---|---|
| ESP-IDF | Apache-2.0 | https://github.com/espressif/esp-idf |
| esp32-camera | Apache-2.0 | https://github.com/espressif/esp32-camera |
| esp-tflite-micro | Apache-2.0 | https://github.com/espressif/esp-tflite-micro |
| esp-nn | Apache-2.0 | https://github.com/espressif/esp-nn |
| cJSON | MIT | https://github.com/DaveGamble/cJSON (via the ESP Component Registry) |
| esp-mqtt | Apache-2.0 | https://github.com/espressif/esp-mqtt (via the ESP Component Registry) |
| esp_new_jpeg | Espressif MIT (Espressif chips only), prebuilt library | https://components.espressif.com/components/espressif/esp_new_jpeg |
| stb_image_resize2 v2.18 | MIT / Public Domain | https://github.com/nothings/stb |

Every dependency above except stb is a Component Registry dependency
resolved at build time and pinned in `dependencies.lock`;
`stb_image_resize2.h` is vendored verbatim under
`components/image_pipeline/third_party/`. No model ships in the firmware:
both are trained on this meter's own pictures and uploaded to the device.
