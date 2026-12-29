---
icon: lucide/download
---

# Getting Started

!!! tip "Don't want to install ESP-IDF?"
    The [browser-based web installer](install/index.html) flashes the latest
    release straight from Chrome or Edge over USB and then asks for
    your WiFi — skip to [step 4](#4-point-the-camera-and-mark-what-to-read)
    once it's done.

## 1. Install the toolchain

This project builds with native ESP-IDF (`idf.py`), not PlatformIO or
Arduino:

```bash
git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
~/esp/esp-idf/install.sh esp32s3
. ~/esp/esp-idf/export.sh
```

You'll need to re-run the `export.sh` line in every new shell before
using `idf.py` (or add it to your shell profile).

## 2. Build and flash

```bash
git clone https://github.com/fabianwimberger/esp32-s3-analog-meter-reader.git
cd esp32-s3-analog-meter-reader/firmware
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor   # adjust the port for your OS
```

The default board is the Seeed XIAO ESP32-S3 Sense
(`-DBOARD=xiao_s3_sense`, already the default). See
[Hardware](hardware.md) for wiring notes and optional add-ons.

After this first serial flash, firmware updates go over the network
(see [Configuration](configuration.md#firmware-update-ota)).

## 3. First-boot WiFi setup

With the board still on USB, the quickest way is:

```bash
python tools/provision.py --port /dev/ttyACM0
```

It needs pyserial, which the ESP-IDF environment from step 1 has. It
lists the networks the device sees, asks for the password without
echoing it, and prints the device's address once it has joined. The
credentials are tested before they are saved.

Without a computer at hand, the device also opens an open WiFi access
point named `esp32-s3-meter-<last 4 hex digits of its MAC>` whenever no
WiFi is configured. Connect to it and visit `http://192.168.4.1/`.
You'll be asked for:

- Your WiFi network (pick it from the list) and its password
- Optionally an **admin password** (8-63 characters). Leave it empty
  and the web UI stays open to anyone on your network; set it and every
  page and API endpoint requires HTTP Basic Auth (`admin`). You can turn
  it on or off later from the Connect page's Security form.

Submitting the form saves your settings and restarts the device, which
then joins your WiFi network.

## 4. Point the camera and mark what to read

Once connected, visit `http://<device-ip>/` (username `admin` and the
password you set, if you set one). The page is a setup wizard over a
full-width live view (the camera wakes with the LEDs on, 3 fps):

1. **Aim & rotate** — toggle the LEDs to judge glare, switch the grid on,
   then rotate and/or **mirror** until the meter reads the right way round.
   Raise **Sensor zoom** so only the digit wheels and dials fill the frame
   (`2×` works well on typical water meters — it crops the sensor natively
   with no upscaling, giving sharper crops and faster decodes; re-mark the
   windows if you change zoom later). *Next* saves it.
2. **Digits** — one window per digit wheel: pick its factor (place
   value, 1000× down to 0.1×; they must be consecutive), *Add digit*,
   drag a box around that wheel, fine-tune with the − / + buttons. The
   windows order themselves by factor and the decimal point follows.

   ![Setup wizard marking digit wheels and analog dials at 2x sensor zoom](images/setup-digits.png)
3. **Dials** — analog sub-dials only: *Add dial*, drag from the pivot to
   the rim. Set the scale optically: *Add point*, click marks on the dial
   whose values you know (two or more), type each value and *Apply scale*.
   If the marks can't be read, use the reading-based calibration instead
   (needs the analog model).
4. **Test read** — runs the pipeline once and shows every window's raw
   value. Both slots need an uploaded model first, so upload trained ones
   from the Maintenance section before expecting digits.
5. **Dataset** (optional) — type what the meter reads and *Capture*: every
   digit window's crop is labeled and kept in the browser, then
   *Download JSON* for training (see `models/` in the same repository).
6. **Connect** — post-processing, MQTT (Home Assistant), optional TFTP
   image uploads, and model upload (Maintenance), none of which need the
   camera. Enable MQTT (standalone — no TFTP server required; TFTP is
   optional for archiving crops), then **Finish** opens the **Overview**:
   the current and previous value, raw value, status, process/session
   info, and the cached last frame with the windows and their values
   drawn on it. Once configured, opening `http://<device-ip>/` from any
   browser lands directly on Overview without waking the camera; the
   **Setup** button in the top bar returns to the wizard.

   ![Overview page showing a live water meter reading](images/overview.png)

If a reading fails, it's almost always a window needing re-marking —
see [Troubleshooting](troubleshooting.md).

## 5. Wire up MQTT (standalone)

Still on the Connect page, enable MQTT, enter your broker's host/port
and credentials, and save. TFTP can stay disabled. The device restarts,
connects, publishes the Home Assistant discovery configs, and then a
reading every 60 seconds. No entry needed on the Home Assistant side —
it shows up as the `watermeter` device, and an existing AI-on-the-edge
meter with that identity keeps its entities.

![Connect page with standalone MQTT enabled and optional TFTP disabled](images/connect-mqtt.png)

## What's next

- [Configuration](configuration.md) — every setting and API endpoint
- [Hardware](hardware.md) — camera sensor options, optional RTC wiring
- [Architecture](architecture.md) — how the pipeline actually works
