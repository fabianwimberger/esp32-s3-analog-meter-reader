---
icon: lucide/download
---

# Installation

You need a Seeed XIAO ESP32-S3 Sense with the OV3660 camera, a USB cable and a WiFi network. [Hardware](hardware.md) covers the lens, the LEDs and the holder.

## 1. Flash the firmware

=== "Web installer"

    Connect the board over USB and open the installer in Chrome or Edge on a desktop. It flashes the latest release and then asks for your WiFi, so continue with [step 3](#3-upload-the-models).

    [Open the web installer](install/index.html){ .md-button .md-button--primary }

=== "Build from source"

    The project builds with native ESP-IDF (`idf.py`), not PlatformIO or Arduino.

    ```bash
    git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
    ~/esp/esp-idf/install.sh esp32s3
    . ~/esp/esp-idf/export.sh # (1)!

    git clone https://github.com/fabianwimberger/esp32-s3-analog-meter-reader.git
    cd esp32-s3-analog-meter-reader/firmware
    idf.py set-target esp32s3
    idf.py build # (2)!
    idf.py -p /dev/ttyACM0 flash monitor # (3)!
    ```

    1.  Run this line again in every new shell before using `idf.py`, or add it to your shell profile.
    2.  The default board is `xiao_s3_sense`. Select another one with `-DBOARD=<name>`.
    3.  Adjust the port for your system.

After this first flash, updates go [over the network](configuration.md#firmware-update-ota).

## 2. Set up WiFi

The web installer does this for you. After a build from source, use one of these:

=== "Over USB"

    ```bash
    python tools/provision.py --port /dev/ttyACM0
    ```

    It needs pyserial, which the ESP-IDF environment has. It lists the networks the device sees, asks for the password without showing it and prints the device's address. The password is tested before it is saved.

=== "Access point"

    With no WiFi saved, the device opens an open access point named `esp32-s3-meter-<last 4 hex digits of its MAC>`. Connect to it and visit `http://192.168.4.1/`.

    - Pick your WiFi network and enter its password.
    - Optionally set an **admin password** (8-63 characters). Without one, the web UI is open to everyone on your network.

    The device saves and restarts into your network.

## 3. Upload the models

No model ships in the firmware. Download the two files:

- [Digit model](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/raw/main/models/models/digits/output/gendigits_0005_s2_q.tflite) (`gendigits_0005_s2_q.tflite`)
- [Analog model](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/raw/main/models/models/dials/output/gendials4_s2_q.tflite) (`gendials4_s2_q.tflite`)

Open `http://<device-ip>/` (user `admin`, if you set a password). Go to step 6 **Connect**, turn on **Maintenance mode**, and upload each file into its slot. The device restarts after each upload, which also ends maintenance mode, so turn it on again before the second file.

## 4. Mark what to read

The setup wizard shows a live view. The camera wakes with the LEDs on.

1. **Aim & rotate.** Toggle the LEDs to judge glare and switch the grid on. Rotate or mirror until the meter reads the right way round. Raise **Sensor zoom** until the digit wheels and dials fill the frame; `2×` works well on typical water meters.
2. **Digits.** One window per digit wheel. Pick its place value (10000× down to 0.0001×, consecutive), press *Add digit* and drag a box around the wheel.
3. **Dials.** Analog sub-dials only. Press *Add dial* and drag from the pivot to the rim. Then press *Add point*, click two or more marks whose values you know, type each value and *Apply scale*.
4. **Test read.** Reads once and shows every window's value and confidence.
5. **Dataset** (optional). Type what the meter reads and press *Capture* to keep labeled digit crops in the browser. *Download JSON* saves them for [training](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/tree/main/models).
6. **Connect.** Set post-processing, MQTT and optional TFTP upload, then **Finish**.

<figure markdown="span">
  ![The setup wizard marking digit wheels and analog dials at 2x sensor zoom](images/setup-digits.webp)
  <figcaption>Digit windows in red, dial windows in green, on an example meter image</figcaption>
</figure>

If a test read fails, a window usually needs marking again. See [Troubleshooting](troubleshooting.md).

## 5. Connect MQTT

On the **Connect** page, enable MQTT, enter the broker's host, port and login, and save. The device restarts, sends the Home Assistant discovery messages and then a reading every 60 seconds.

<figure markdown="span">
  ![The Connect page with MQTT enabled and TFTP upload off](images/connect-mqtt.webp)
</figure>

In Home Assistant it appears as the `watermeter` device without further setup. An existing AI-on-the-edge meter with that identity keeps its entities.

**Finish** opens the **Overview** with the current and previous value, raw value, status and the last frame. From then on, `http://<device-ip>/` opens it directly; **Setup** in the top bar goes back to the wizard.

<figure markdown="span">
  ![The Overview page showing a live water meter reading](images/overview.webp)
  <figcaption>A configured meter</figcaption>
</figure>
