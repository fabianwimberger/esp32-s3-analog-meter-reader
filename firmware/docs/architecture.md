---
icon: lucide/workflow
---

# Architecture

A tour of how the pieces fit together. For the component-by-component
reference, see
[`ARCHITECTURE.md`](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/blob/main/ARCHITECTURE.md)
in the repository root.

## Stack

Native ESP-IDF v6.1 (no PlatformIO, no Arduino), targeting ESP32-S3.
Camera capture via `espressif/esp32-camera`; inference via
`espressif/esp-tflite-micro`; MQTT via `espressif/mqtt`; image upload
via plain TFTP (UDP, no auth); config as JSON
(cJSON) in NVS; optional HTTP Basic Auth (off until a password is set)
with a self-contained SHA-256 password hash. The partition table has two
2MB app slots: `POST /ota` writes the spare one and the bootloader rolls
back an image that fails to confirm itself. The table itself is a
one-time serial flash.

## The reading pipeline

```
Camera -> Rotate/Align -> Resize -> Classify -> Compose -> Publish (MQTT) / Upload (TFTP)
```

1. **Capture** — `camera_sensor` wakes the camera (LEDs on, ~4s for
   exposure to settle) and grabs one JPEG frame; the camera sleeps
   again right after.
2. **Rotate** — the frame is turned by the configured rotation. Every
   reading window is sampled
   through that transform bilinearly, never nearest-neighbor; a window leaving the frame is
   rejected rather than silently filled.
3. **Resize** — each window, whatever its size, is resized to its
   model's input with stb_image_resize2 (Mitchell down, Catmull-Rom up,
   an unchanged axis copied), which is what the models are trained
   against.
4. **Classify** — digit windows go to the digit model (0–9 or "N"),
   dial windows to the analog model, which returns the needle angle;
   each dial's own scale turns that angle into a value.
5. **Compose** — the windows are the meter's positions, most
   significant first, combined into one reading with dials kept
   consistent with the dial below them. A digit mid-roll ends the read,
   unless the previous reading can supply that digit.
6. **Post-process** — the reading is gated against the last accepted
   one (only that single value is kept, in NVS). All gates are off by
   default: the rollover check, a maximum change per read, no negative
   rates unless allowed, and a threshold below which the previous value
   is kept. A rejected read keeps the previous value, and that is what
   gets published.
7. **Publish / upload** — if MQTT is enabled, the reading is published
   every 60 seconds; a Home Assistant discovery message goes out on
   every broker connect. If TFTP upload is enabled, the full frame plus every
   window's native crop are uploaded as JPEGs alongside every reading.

## Deliberate limitations

- **No Secure Boot or image signing.** OTA images are unsigned and
  accepted with whatever auth the UI has — which may be none. The
  bootloader's rollback, not a signature, is the safety net: an image
  that never comes up is reverted automatically, and the endpoint only
  exists once the two-slot table is flashed over serial.

## Testing philosophy

Anything with no hardware dependency — rotation/warp and resize,
needle-angle scales and
reading composition, the last-value post-processing gates, config JSON
encode/decode, MQTT payload building, Improv Serial framing, HTTP Basic
Auth parsing and SHA-256 — is unit-tested on the host via ESP-IDF's
`linux` target (`test/host`), not just build-checked. Code that
genuinely needs hardware (the camera driver, TFLite Micro's kernels,
the MQTT client itself) is compile-verified against the real esp32s3
target instead.
