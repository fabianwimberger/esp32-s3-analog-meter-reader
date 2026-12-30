---
icon: lucide/house
hide:
  - navigation
  - toc
  - path
---

<div class="hero" markdown>
<div class="hero__text" markdown>

# Put your meter into Home Assistant

A small ESP32-S3 camera reads the digit wheels and dials of a water, gas or electricity meter on the device itself and sends the value over MQTT. No cloud, no app, no SD card.

[Get started](getting-started.md){ .md-button .md-button--primary }
[How it works](architecture.md){ .md-button }

</div>
<div class="hero__media" markdown>

<video autoplay muted loop playsinline controls poster="images/demo-poster.webp" src="images/demo.mp4" aria-label="Web UI of the device: digit wheels and dials are marked on the meter picture, a test read and the MQTT settings follow, then the Overview shows 42.7316"></video>

</div>
</div>

<div class="grid cards" markdown>

-   :lucide-cpu: **Reads on the device**

    ---

    Small int8 CNNs for digit wheels and needle dials. Images leave the device only through its web UI, or by TFTP upload if you enable it.

-   :lucide-scan: **Up to 16 windows**

    ---

    Draw digits and dials on a live view. Rotation, mirroring, sensor zoom and dial scales are set in the browser.

-   :lucide-house: **Home Assistant ready**

    ---

    MQTT autodiscovery creates one device with 17 entities. A reading is published every 60 seconds.

-   :lucide-shield-check: **Filters misreads**

    ---

    Optional gates compare each reading with the last accepted one and reject jumps and decreases.

</div>

## Quick start

You need a [Seeed XIAO ESP32-S3 Sense](https://www.seeedstudio.com/XIAO-ESP32S3-Sense-p-5639.html) with the OV3660 camera and a USB cable.

1. Open the [web installer](install/index.html) in Chrome or Edge on a desktop and flash the board.
2. Enter your WiFi when the installer asks.
3. Open the device's web UI, upload the two models and mark the digits and dials.

[Installation](getting-started.md) has each step, and how to build from source.

!!! warning "No login by default"

    Anyone on your network can change settings and upload firmware. [Set a password](configuration.md#security) if others use that network.

## A closer look

=== "Overview"

    ![The Overview page with value, previous value, raw value, status and the last camera frame](images/overview.webp)

=== "Setup"

    ![The setup wizard marking five digit wheels and four dials on the live view](images/setup-digits.webp)

=== "Pressure gauge"

    ![The Overview page of a pressure gauge: a green box around the dial and the value 2.26](images/pressure-gauge.webp)

=== "MQTT"

    ![The Connect page with MQTT enabled and TFTP upload off](images/connect-mqtt.webp)

<p class="fine">The water meter pictures show an example image. The pressure gauge is a real one.</p>
<p class="fine">The meter holder is a printable part: <a href="https://3d.fabianwimberger.at/analog-meter-holder/">analog meter holder</a>.</p>
