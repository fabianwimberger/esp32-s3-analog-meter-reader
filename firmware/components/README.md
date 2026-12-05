# components/

First-party components. `esp32-camera`, `esp-tflite-micro` and `esp-nn`
come from the ESP Component Registry at build time, not described here.

Naming pattern: `*_decode` / `*_codec` / `*_payload` is the pure-C,
host-tested logic (`test/host`); the sibling component is the thin
ESP32-only wrapper around hardware or a library. This keeps portable
logic unit-testable without the hardware target.

| Component | Purpose |
|---|---|
| `board` | Fixed-name wrapper for `boards/${BOARD}/` (pin map, LED) |
| `camera_sensor` | Sensor detect-by-PID + tuning; JPEG capture |
| `image_pipeline` | Rotation/mirror warp, ROI extract, RGB→gray. Pure C, host-tested |
| `classifier_decode` | Tensor-shape → type inference, argmax, index→value. Pure C, host-tested |
| `classifier` | `esp-tflite-micro` behind a small C API; esp32s3-only |
| `meter_reading` | Needle-angle → value scales and position composition. Pure C, host-tested |
| `meter_postprocess` | Last-accepted-reading gates: rollover, max rate, negative rate. Pure C, host-tested |
| `flow_controller` | Camera → ROI → classify → post-process wiring; loads each slot's model from the `models` partition (mmap) |
| `config_codec` | `config_t` JSON encode/decode + schema version. Pure C, host-tested |
| `config_store` | NVS persistence for config JSON and the last accepted reading |
| `auth_codec` | Basic-Auth header parsing + base64. Pure C, host-tested |
| `auth` | Self-contained SHA-256 password hashing. Pure C, host-tested |
| `web_ui` | SoftAP setup page (with network scan) + authenticated app (ROI/MQTT/TFTP/maintenance/model/capture/classify) |
| `net_mqtt_payload` | HA discovery + state JSON builders. Pure C, host-tested |
| `net_mqtt` | `espressif/mqtt` wrapper; esp32s3-only |
| `net_wifi` | STA with endless reconnect, setup AP (APSTA), network scan, credential trial |
| `improv_codec` | Improv Serial framing: parser + packet builders. Pure C, host-tested |
| `improv` | Improv Serial on the USB-Serial/JTAG port: WiFi provisioning, device info, scan |
| `net_tftp` | Minimal TFTP upload client (WRQ, raw UDP sockets, no extra dependency); esp32s3-only |
| `time_sync` | SNTP + RTC sync orchestration |
| `rtc_pcf8563` | Optional PCF8563 I2C RTC driver |

MQTT and TFTP upload are the network integrations; InfluxDB/Webhook/Prometheus are
out of scope. Firmware updates go over `POST /ota` into the spare app slot
(with bootloader rollback); the partition table itself is a one-time serial
flash. See [ARCHITECTURE.md](../ARCHITECTURE.md).
