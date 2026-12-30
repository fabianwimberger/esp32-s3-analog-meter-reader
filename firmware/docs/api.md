---
icon: lucide/terminal
---

# HTTP API

The web UI uses these endpoints, and you can call them too. With a password set, every one of them needs HTTP Basic auth (user `admin`). JSON request bodies may be up to 4096 bytes. [Settings](configuration.md) explains what the values mean.

```bash
curl -u admin:<password> http://<device-ip>/info
curl -u admin:<password> http://<device-ip>/classify
curl -u admin:<password> http://<device-ip>/capture -o snapshot.jpg
```

## Endpoints

| Endpoint | Purpose |
|---|---|
| [`GET /`](#pages) | Web UI |
| [`GET /status`](#get-status) | Last reading and system info |
| [`GET /classify`](#get-classify) | Read now |
| [`GET /info`](#get-info) | Sensor, app slot, models |
| [`GET /config`](#get-config) | Current settings |
| [`GET /capture`, `GET /last_frame`](#pictures) | Camera pictures |
| [`GET /roi/preview`, `/roi/angle`, `/roi/samples`](#single-windows) | Single windows |
| [`POST /rois/set`](#post-roisset) | Rotation and reading windows |
| [`POST /camera/zoom`, `/led/set`](#camera-and-leds) | Sensor zoom and lights |
| [`POST /postprocess/set`, `/prevalue/set`](#post-processing) | Gates and baseline |
| [`POST /mqtt/set`, `/tftp/set`](#mqtt-and-tftp) | Outputs |
| [`POST /auth/set`](#post-authset) | Password |
| [`POST /maintenance/set`, `/model/update`, `/ota`](#maintenance-model-and-firmware) | Maintenance, model, firmware |
| [`GET /scan`, `POST /setup`](#setup-access-point) | Setup access point only |

## Pages

`GET /` serves the setup wizard and Overview. On the setup access point it serves the WiFi form.

## GET /status

The last completed read, without waking the camera or waiting for a running one.

```json
{
  "has_read": true,
  "value": 117.3642, "previous_value": 117.3642, "raw_value": 117.3643,
  "raw_text": "0011N.3643", "value_valid": true, "accepted": true,
  "error": "no error", "postprocess": "accepted", "precision": 4,
  "confidence": 0.97,
  "read_at": 1789228564, "rounds": 113,
  "rois": [ "...as in /classify..." ],
  "maintenance": false,
  "uptime_s": 20159, "heap_internal": 63124,
  "heap_psram": 7336876, "heap_psram_largest": 5767168,
  "rssi": -50, "cpu_temp_c": 54.0
}
```

- Before the first read, `has_read` is false, `value` and `raw_value` are `null`, `error` is `no reading yet`, `rounds` is 0 and the other reading fields are absent.
- `previous_value` is the post-processing baseline: the last accepted reading with post-processing on, or the one seeded with `/prevalue/set`. It is `null` when there is none.
- `read_at` is Unix time in seconds, `0` without a clock. `rssi` and `cpu_temp_c` are left out when unavailable.

## GET /classify

Runs a reading now.

```json
{
  "value": 123.4567,
  "raw_value": 124.4567,
  "accepted": false,
  "postprocess": "rate_too_high",
  "raw_text": "12N.4567",
  "error": "N filled + Rate too high - Read: 12N.4567 - Published: 123.4567",
  "confidence": 0.94,
  "rois": [
    {"name": "dig1", "type": "digit", "raw": 1.0, "value": 1.00, "confidence": 0.99},
    {"name": "ana1", "type": "dial", "raw": 256.7, "value": 7.13, "confidence": 0.97}
  ]
}
```

| Field | Meaning |
|---|---|
| `value` | The reading; the last accepted one after a rejection. `null` when a digit shows "N" and cannot be filled |
| `raw_value` | Composed value before post-processing |
| `raw_text` | Reading as read, with "N" kept |
| `accepted` | Whether the reading passed |
| `postprocess` | `baseline`, `accepted`, `unchanged`, `rate_too_high`, `negative_rate` or `no_value` |
| `error` | The same line as the Home Assistant `error` entity |
| `confidence` | The lowest window's |
| `rois[].raw` | Model output: the digit, or the needle angle in degrees |
| `rois[].value` | What the window contributes after its scale |

| Status | Cause |
|---|---|
| `409` | No windows saved, or a window's model is missing |
| `500` | Read failed, for example a window outside the frame, or out of PSRAM |
| `503` | Maintenance mode |

## GET /info

```json
{"sensor": "OV3660", "partition": "ota_0",
 "models": {"digit": {"source": "uploaded", "width": 30, "height": 48}, "analog": {"source": "none"}}}
```

`sensor` is `unknown` when no supported camera was found. A model's `source` is `uploaded`, `none` or `none (uploaded model rejected)`. Once the camera has run, `exposure` adds `rows`, `vts_rows`, `gain_x` and `night_mode`.

## GET /config

Returns `rotation`, `mirror`, `zoom`, `zoom_x`, `zoom_y`, `decimals`, `auth.is_set`, `rois`, `postprocess`, and the `mqtt` and `tftp` settings without passwords.

## Pictures

| Endpoint | Returns |
|---|---|
| `GET /capture` | One fresh JPEG. Wakes the camera and keeps it on for 30 seconds |
| `GET /last_frame` | The cached JPEG of the last read, or `204` if there is none. Never wakes the camera |

The camera is off between readings. Setup requests keep it awake for 30 seconds, so the next one does not wait about 4 seconds for it to wake.

## Single windows

`i` is the index of a saved window, most significant first. An unknown index gives `404`.

`GET /roi/preview?i=<index>&resized=<0|1>`
:   JPEG of the window from a fresh frame: its native crop, or resized to what the model sees.

`GET /roi/angle?i=<index>`
:   Reads one dial and returns `{"angle": 123.4, "confidence": 0.93}`. Dial windows only (`400` otherwise). It does not change the last reading.

`GET /roi/samples?resized=<0|1>&type=<digit|analog>`
:   Crops of all saved windows from one frame, as a binary bundle (`application/octet-stream`). `type` is optional. The Dataset step uses it.

??? info "Bundle layout"

    An 8-byte header: `SMP1`, the number of windows, three zero bytes. Then per window 8 bytes (index, type with 1 for analog, width and height as 16-bit little-endian, channels, 0) followed by the pixels.

## POST /rois/set

Saves rotation, mirror and all windows together, and clears the stored previous value.

```json
{
  "rotation": 3.0,
  "mirror": false,
  "decimals": 4,
  "rois": [
    {"name": "dig1", "type": "digit", "place": 0, "x": 266, "y": 120, "w": 18, "h": 32},
    {"name": "ana1", "type": "analog", "place": -1, "x": 172, "y": 238, "w": 80, "h": 80,
     "min_angle": 0, "max_angle": 0, "min_value": 0, "max_value": 10, "ccw": false}
  ]
}
```

`rotation`, `decimals` (0-8) and `rois` (up to 16) are required. Windows are stored most significant first.

| Field | Meaning |
|---|---|
| `mirror` | Flip left to right before rotating. Default false |
| `name` | Up to 11 characters, used in TFTP file names. Other than letters, digits, `-`, `_` become `_`. Default `dig<n>` or `ana<n>` |
| `type` | `digit` or `analog` |
| `place` | Power of ten the window reads: 0 units, 1 tens, -1 tenths. Without it, the order and `decimals` decide. Places must be consecutive |
| `x`, `y`, `w`, `h` | Box in the mirrored and rotated view. `w` and `h` 4-2048 pixels |
| `min_angle`, `max_angle` | Where the scale starts and ends: degrees, 0 is up, clockwise. Default 0; equal means a full turn |
| `min_value`, `max_value` | What the dial reads there. Default 0 and 10 |
| `ccw` | The dial counts counterclockwise. Default false |
| `decimals` (in a window) | Analog only, 0, 1 or 2. Default 0 |
| `scale_points` | Analog only, up to 8 `{"angle": …, "value": …}` points between the ends, in order. Invalid points are dropped and the two ends apply |

The top-level `decimals` is how many positions come after the decimal point; with `place` given it is recomputed. A dial above another dial takes the digit that fits the one below; the lowest position keeps its fraction, and a single analog window reads its mapped value. The highest dial with `decimals` above 0 becomes the lowest reading position: windows below it are ignored, and the published precision is that dial's places plus its own decimals (a gauge at 1× with `decimals: 2` publishes two). A 0-10 utility dial is `0, 0, 0, 10`; a gauge from 0 at 7:30 to 200 at 4:30 is `225, 135, 0, 200`. A needle outside a partial scale snaps to the nearer end.

## Camera and LEDs

`POST /camera/zoom`
:   `{"zoom": 2.0, "x": 0.5, "y": 0.5}`. `zoom` 1.0 to 8.0; `x` and `y` (0 to 1, optional) move the window. Takes effect when the camera next powers up. Values select a sensor step: below 1.2 the full frame, from 1.2 1.28×, from 1.7 2×, from 2.4 2.56×, from 3.0 3.2× and from 6.0 6.4× (see [Camera view](configuration.md#camera-view)).

`POST /led/set`
:   `{"on": true}`. Switches the lights until the camera next wakes or sleeps.

## Post-processing

`POST /postprocess/set`
:   All six fields are required and the numbers not negative. See [the settings](configuration.md#post-processing).

```json
{
  "use_previous": true,
  "check_digit_increase": true,
  "allow_negative_rate": false,
  "max_rate": 0.05,
  "change_rate_threshold": 0.02,
  "pre_value_age_s": 720
}
```

`POST /prevalue/set`
:   `{"value": 117.3}` sets the last accepted reading by hand. It is stored like an accepted one.

## MQTT and TFTP

Both save and restart the device.

`POST /mqtt/set`

```json
{
  "enabled": true,
  "host": "192.168.1.10",
  "port": 1883,
  "username": "",
  "password": "",
  "device_name": "",
  "meter_type": "water",
  "unit": ""
}
```

`enabled` is required. `host` and `port` (1-65535, default 1883) are only required when enabling. An empty `password` keeps the stored one. A missing `device_name` keeps the stored name, an empty one resets it to `watermeter`. `meter_type` is `water`, `gas`, `energy`, `power` or `none`.

`POST /tftp/set`

```json
{
  "enabled": true,
  "host": "192.168.1.10",
  "port": 69,
  "remote_dir": "meters"
}
```

`enabled` is required. `host` and `port` (1-65535, default 69) are only required when enabling.

Longest values: `host` 127, `username` and MQTT `password` 63, `unit` 15, `remote_dir` 63 bytes; longer ones are cut.

## POST /auth/set

```json
{"enabled": true, "password": "8-63 chars"}
```

`enabled: false` clears the password. Takes effect on the next request.

## Maintenance, model and firmware

`POST /maintenance/set`
:   `{"enabled": true}`. Suspends readings. Not stored; a restart ends it.

`POST /model/update?slot=<digit|analog>`
:   The raw `.tflite` file as the body (1 KB up to the slot size). `slot` defaults to `digit`. Needs maintenance mode. A file without the `TFL3` identifier is refused before the slot is erased. An interrupted upload leaves the slot empty. The device restarts after a successful upload.

    ```bash
    curl -u admin:<password> -d '{"enabled":true}' http://<device-ip>/maintenance/set
    curl -u admin:<password> --data-binary @gendials4_s2_q.tflite \
      "http://<device-ip>/model/update?slot=analog"
    ```

`POST /ota`
:   A raw app image (64 KB up to the 2 MB slot) as the body. Needs maintenance mode. The device restarts into it; see [Firmware update](configuration.md#firmware-update-ota).

    ```bash
    curl -u admin:<password> --data-binary @build/esp32-s3-meter.bin \
      "http://<device-ip>/ota"
    ```

## Setup access point

These exist only while the device runs its own access point.

`GET /scan`
:   Visible networks, strongest first: `[{"ssid": "my-network", "rssi": -47, "secure": true}]`.

`POST /setup`

```json
{"ssid": "my-network", "wifi_password": "...", "admin_password": "optional, 8-63 chars"}
```

On first boot no password is needed and an empty `admin_password` leaves the web UI open. On the fallback access point the existing password is required, an empty `admin_password` keeps it, and all other settings are kept. The device then saves and restarts.
