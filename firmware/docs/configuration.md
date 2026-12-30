---
icon: lucide/sliders-horizontal
---

# Settings

Everything is set in the web UI at `http://<device-ip>/`; there is no file to edit. The settings are stored on the device as JSON in NVS. The [HTTP API](api.md) offers the same through requests.

## Security

The web UI is open by default. On the **Connect** page, **Require a password** with 8-63 characters protects every page and request with HTTP Basic auth (user `admin`). Clearing it opens the UI again. Neither needs a restart.

!!! warning "Plain HTTP"

    The password travels unencrypted. Use the device only on a network you trust.

A forgotten password means erasing the flash, see [Troubleshooting](troubleshooting.md#i-forgot-the-admin-password).

## WiFi

WiFi is set during [installation](getting-started.md#2-set-up-wifi), over USB or through the device's own access point. [How it works](architecture.md#wifi-at-start-up) shows what happens when the network is not there.

## Camera view

| Setting | What it does |
|---|---|
| LEDs | Switches the lights while you look. The camera switches them again on its next wake or sleep |
| Rotation | Degrees clockwise, applied after mirroring |
| Mirror | Flips the image left to right, for a reflected view |
| Sensor zoom | 1×, 1.28×, 2×, 2.56×, 3.2× or 6.4×, with arrows to move the window |

Zoom crops the sensor, so it never scales up. 1× is the full 2048×1536 sensor scaled down to 1600×1200; 1.28× is a native 1600×1200 crop and sharper; 2×, 2.56×, 3.2× and 6.4× are native 1024×768, 800×600, 640×480 and 320×240 windows. Mark the windows again after changing zoom.

The live view shows 3 pictures a second and pauses after about 10 minutes.

## Reading windows

Up to 16 windows, digits and dials together, each 4 to 2048 pixels wide and high.

| Setting | What it does |
|---|---|
| Place value | The window's position: 10×, 1×, 0.1× and so on. Places must be consecutive, and the decimal point follows from them |
| Scale (dials) | Start and end angle and value, and the direction. Equal angles mean a full turn |
| Scale points (dials) | Marks you click on the dial. Two set the scale; more are interpolated between, which corrects uneven spacing |
| Decimal places (dials) | 0, 1 or 2 more places from this dial. It then is the lowest position, and windows below it are ignored |
| Preview | The window's crop, and what the model sees |

Make a dial window square and centered on the needle's pivot; dragging from pivot to rim does that. A dial above another dial takes the digit that fits the one below it.

<figure markdown="span">
  ![The Overview page of a pressure gauge: a green box around the dial and the value 2.26](images/pressure-gauge.webp)
  <figcaption>One dial window with scale points at 1, 2 and 3 bar reads a pressure gauge</figcaption>
</figure>

!!! note "Saving windows resets the previous value"

    The stored last reading is cleared, because it belonged to the old geometry.

??? info "Calibrating a dial from a reading"

    If you cannot read the dial's marks, open **Or calibrate from a reading**. Capture the needle angle at two different positions, type what the gauge shows each time and apply. This needs the analog model.

## Post-processing

Each reading is compared with the last accepted one. Only that value is kept, never a history. A rejected read publishes the previous value, gives the reason in the `error` entity and leaves the baseline as it is. Everything is off by default, and changes apply to the next read.

| UI label | API field | Default | Effect |
|---|---|---|---|
| Compare with the last reading and reject jumps/regressions | `use_previous` | off | Turns on the three settings below. Also fills a half-turned "N" digit from the last reading |
| Check digit increase consistency (rollover) | `check_digit_increase` | off | A digit may only step up once the position below it passed from 9 to 0 |
| Allow negative rates | `allow_negative_rate` | off | Accepts a lower value than last time |
| Max change per read | `max_rate` | 0 (off) | Rejects a larger change |
| Ignore changes below | `change_rate_threshold` | 0 (off) | Keeps the previous value for changes up to this size |
| Discard a stored reading older than (seconds) | `pre_value_age_s` | 0 (never) | An older stored value is not compared; the next reading becomes the new baseline |

The rollover check corrects the value instead of rejecting it: 117.5 does not become 118.5 while the tenths still read .5, and a missed step is added (117.0 becomes 118.0 when the tenths did roll over).

On the Overview, **Previous value** seeds the baseline by hand, for example with the meter's value at installation.

## MQTT

| Setting | Default | Notes |
|---|---|---|
| Enabled | off | Needs a broker host |
| Broker host, port | port 1883 | Plain `mqtt://`, no TLS |
| Username, password | empty | An empty password keeps the stored one |
| Device name | `watermeter` | 1-24 characters of `a-z`, `0-9`, `-`, `_`. Sets the Home Assistant device, the topic prefix and the DHCP host name. Give a second meter its own name |
| Meter type | water | Sets the device class and statistics |
| Unit override | from meter type | `m3` and `ft3` become `m³` and `ft³` |

Saving restarts the device. The meter type files the reading under Home Assistant's Water, Gas or Energy dashboard with long-term statistics.

| Meter type | `device_class` | `state_class` | Unit |
|---|---|---|---|
| `water` | `water` | `total_increasing` | `m³` |
| `gas` | `gas` | `total_increasing` | `m³` |
| `energy` | `energy` | `total_increasing` | `kWh` |
| `power` | `power` | `measurement` | `W` |
| `none` | none | `measurement` | none |

### Topics

All topics are retained and start with the device name, `watermeter` by default. This is the scheme of an AI-on-the-edge-device meter, so an existing Home Assistant installation keeps its device and its 17 entities.

| Topic | Payload |
|---|---|
| `watermeter/main/value` | Accepted, or last accepted, reading |
| `watermeter/main/raw` | Reading as read, with a half-turned digit as `N` |
| `watermeter/main/error` | `no error`, or what happened |
| `watermeter/main/timestamp` | Time of the last accepted reading (ISO 8601, UTC) |
| `watermeter/main/json` | Summary: `value`, `raw`, `pre`, `error`, `rate`, `timestamp` |
| `watermeter/main/changeabsolut` | Change since the last accepted reading (no entity) |
| `watermeter/main/rate_per_time_unit` | Change per hour |
| `watermeter/main/rate_per_digitization_round` | Change per read |
| `watermeter/status` | `connected`, or `disconnected` as last will |
| `watermeter/{uptime,freeMem,wifiRSSI,CPUtemp,interval,IP,MAC,hostname,fwVersion}` | Device diagnostics |

The `error` entity reads like `N filled - Read: 11N.432 - Published: 117.432` or `Neg. Rate - Read: 11.432 - Published: 117.2932`. Discovery messages go to `homeassistant/sensor/watermeter/<metric>/config`, with the `unique_id` `watermeter-<metric>` the device model `Meter Digitizer` and an `origin` block naming the firmware.

## TFTP image upload

Optional and off by default. After each periodic reading, the device uploads the full frame and every window's crop, for example to collect training pictures.

| Setting | Default | Notes |
|---|---|---|
| Enabled | off | Needs a server host |
| Server host, port | port 69 | |
| Remote directory | empty | Relative to the TFTP root; must already exist |

!!! warning "No login, no encryption"

    TFTP is plain UDP. Use it on your own network only.

The server must allow writes (`tftpd-hpa --create`; dnsmasq's built-in TFTP is read-only). Uploads are best-effort: a failure only logs a warning. Saving restarts the device. Enabling TFTP also starts the 60-second read cycle.

Files are named `<remote_dir>/<device-id>_<unixtime>_<seq>_full.jpg` and `<remote_dir>/<read>_<window>_<device-id>_<unixtime>_<seq>.jpg`. `<read>` is the window's result: `0`-`9` or `N` for digits, one decimal for dials (`5.9_ana2_...`). Crops are saved at their native size after rotation.

## Maintenance and models

**Maintenance mode** suspends readings so that flash can be written. A restart always ends it.

With maintenance mode on, pick the slot (**digit** or **analog**), choose a `.tflite` file and upload. The device restarts and loads it, and `GET /info` shows the result. A bad upload never needs a serial flash. A wrong file is refused before anything is erased; a file that writes but does not load is reported and skipped, so upload a fixed one.

??? info "What a model must look like"

    - Fits its slot: 768 KB digit, 1.75 MB analog
    - Input `[1, H, W, 1 or 3]`, int8 or float32, raw 0-255 pixel values; put any normalization inside the model
    - Digit slot: 11 outputs (0-9 and "N"). Analog slot: 2 outputs (sin, cos). Logits are fine
    - Only these operations: `Conv2D`, `DepthwiseConv2D`, `MaxPool2D`, `AveragePool2D`, `Mean`, `FullyConnected`, `Softmax`, `Reshape`, `Pack`, `StridedSlice`, `Shape`, `Add`, `Mul`, `Pad`, `Concatenation`, `Quantize`, `Dequantize`, `Logistic`, `Relu`, `Relu6`, `LeakyRelu`, `HardSwish`

## Firmware update (OTA)

With maintenance mode on, upload the app image `build/esp32-s3-meter.bin` (not a merged factory image). It is written to the spare slot and the device restarts into it.

The new firmware is kept only once its web server has started; otherwise the next reset returns to the previous image. `GET /info` reports the running slot (`ota_0` or `ota_1`). OTA needs the two-slot partition table, which is written by a serial flash.
