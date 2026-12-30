---
icon: lucide/workflow
---

# How it works

## The reading pipeline

With MQTT or TFTP enabled, the device reads once every 60 seconds. `GET /classify` and **Read now** run the same reading on demand.

```mermaid
flowchart TB
  M([Meter]):::ext --> C[Capture<br/>LEDs on, one JPEG]
  C --> W[Cut windows<br/>mirror, rotate, resize]
  W --> D[Digit model<br/>0-9 or N]
  W --> A[Dial model<br/>needle angle]
  D --> K[Compose<br/>places and decimals]
  A --> K
  K --> P[Post-process<br/>optional gates]
  S[(NVS<br/>last accepted value)]:::store <--> P
  P --> O([MQTT to Home Assistant]):::out
  classDef ext stroke:#868d86,stroke-dasharray:4 3
  classDef store fill:#2f98b526,stroke:#2f98b5
  classDef out fill:#2f98b566,stroke:#2f98b5
```

1.  **Capture.** The camera wakes with the LEDs on, waits about 4 seconds for the exposure, takes one JPEG and sleeps again.
2.  **Cut windows.** Each window is sampled through the mirror and rotation (bilinear) and resized to its model's input with stb_image_resize2 (Mitchell when shrinking, Catmull-Rom when growing), as the models were trained. A window outside the frame fails the read.
3.  **Classify.** The digit model answers 0-9 or "N" for a half-turned wheel. The dial model answers the needle angle, and each dial's scale turns it into a value.
4.  **Compose.** The windows are combined, most significant first, with each dial kept consistent with the one below it.
5.  **Post-process.** The value is compared with the last accepted one, if you turned that on.
6.  **Publish.** MQTT gets the values. With TFTP upload on, the frame and crops are uploaded too.

## What happens to a reading

```mermaid
stateDiagram-v2
  state "Windows read" as Read
  state "N digit filled from last value" as Filled
  state "Not composed" as NotComposed
  [*] --> Read
  Read --> Filled: N, last value known
  Read --> NotComposed: N left over
  Read --> Gates: all digits clear
  Filled --> Gates
  Gates --> Accepted: passes, or gates off
  Gates --> Rejected: jump or decrease
  Accepted --> [*]: publishes the value
  Rejected --> [*]: publishes the last accepted value
  NotComposed --> [*]: publishes the old value again
```

Filling needs **Compare with the last reading**. A change within **Ignore changes below** counts as accepted and keeps the previous value.

| Outcome | `value` topic | `error` topic | `value` in `/classify` |
|---|---|---|---|
| Accepted | New reading | `no error`, or `Baseline`, `Rollover`, `Jitter held` | The reading |
| Digit filled | New reading | `N filled - Read: … - Published: …` | The reading |
| Rejected | Last accepted value | `Neg. Rate` or `Rate too high - Read: … - Published: …` | Last accepted value |
| Not composed | The last value again, if there is one | `No value - Read: …` | `null` |

If the read itself fails (no windows, no model, a window outside the frame), `error` says `Read failed - see log`.

## WiFi at start-up

```mermaid
stateDiagram-v2
  state "Setup access point" as Setup
  state "Joining WiFi" as Join
  state "Online" as Online
  state "Fallback access point" as Fallback
  [*] --> Setup: no WiFi saved
  [*] --> Join: WiFi saved
  Setup --> Join: form sent, restart
  Join --> Online: got an address
  Join --> Fallback: none after 2 minutes
  Fallback --> Join: form sent, restart
  Fallback --> Join: unused 5 minutes, restart
```

Once online, a dropped link is retried without limit. Both access points are open WiFi networks at `http://192.168.4.1/`. The fallback one asks for the admin password if one is set, and no readings run while it is up. WiFi can also be set over USB in any of these states; the device tests the password before saving it.

## Building blocks

The firmware is native ESP-IDF v6.1 for the ESP32-S3: `espressif/esp32-camera` for the camera, `espressif/esp-tflite-micro` for inference, `espressif/mqtt`, plain TFTP for image upload, and the settings as JSON in NVS. Flash holds two 2 MB app slots for [updates with rollback](configuration.md#firmware-update-ota) and a partition with the two uploaded models. [ARCHITECTURE.md](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/blob/main/firmware/ARCHITECTURE.md) has the details and measured timings.

!!! warning "Firmware is not signed"

    There is no Secure Boot or image signing. Anyone who can reach the web UI, and knows the password if one is set, can upload firmware.

## Tests

Logic without hardware (warp and resize, dial scales and composition, post-processing, settings JSON, MQTT payloads, Improv framing, Basic auth and SHA-256) is unit-tested on the host with ESP-IDF's `linux` target. The camera, TFLite Micro kernels and MQTT client are only compiled for the real target.

## Where it comes from

This project is inspired by [AI-on-the-edge-device](https://github.com/jomjol/AI-on-the-edge-device) by jomjol and its community, who proved the idea: an ESP32-CAM photographs a meter, a small neural net reads it, and the result goes to the network. Much of this firmware's behavior (post-processing rules, the sin/cos needle encoding, refocusing the stock lens) follows what that project worked out first.

This is a clean-room rewrite for the ESP32-S3, not a fork. It runs on the XIAO ESP32-S3 Sense as sold, needs no SD card and is licensed GPL-3.0-or-later, where the original uses a non-commercial license.
