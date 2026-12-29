---
icon: lucide/sliders-horizontal
---

# Configuration

All runtime configuration is stored as JSON in NVS (see
[Architecture](architecture.md)) and set through the device's own HTTP
API — there's no config file to edit by hand. The web UI at
`http://<device-ip>/` drives all of it. Auth is off by default; once a
password is set, every endpoint below except first-boot `POST /setup`
requires HTTP Basic Auth (username `admin`).

## WiFi setup

**`POST /setup`** — only reachable while the device runs its own
SoftAP.

```json
{"ssid": "my-network", "wifi_password": "...", "admin_password": "optional, 8-63 chars"}
```

**`GET /scan`** — also setup-AP only: the visible networks, strongest
first, for the setup page's list:
`[{"ssid": "my-network", "rssi": -47, "secure": true}]`.

On first boot `POST /setup` is unauthenticated and `admin_password` is
optional:
empty leaves the web UI open, otherwise it becomes the Basic Auth
password. On the fallback access point (the configured network didn't
connect within 2 minutes) it requires Basic Auth when a password is set,
and an empty `admin_password` keeps the existing one rather than
dropping it; every setting except the WiFi credentials is kept. Either
way the device saves and restarts into normal (STA) mode.

## Auth

**`POST /auth/set`**

```json
{"enabled": true, "password": "8-63 chars"}
```

Turns the password on or off without a reboot (the check loads config per
request). `enabled: false` clears it and leaves the whole UI open, which
is the default. Already behind `check_auth`, so once a password is set
you need it to change or clear it.

## Live view and camera power

The camera is off between readings. The web UI's live view wakes it with
the LEDs on and then polls **`GET /capture`** (a single JPEG) three times
a second while the page is open, until 10 minutes pass. Setup requests
keep the camera awake 30 s afterwards, so clicks don't each wait for the
~4 s wake-up.

**`POST /led/set`** — `{"on": true|false}` toggles the illumination LEDs
by hand. Setup-only: the camera's power state owns the LEDs and
re-decides on its next wake or sleep.

## Rotation and reading windows

**`POST /rois/set`** — saves the rotation, mirror, the decimal position
and the reading windows (ROIs) together.

```json
{
  "rotation": 3.0,
  "mirror": false,
  "decimals": 4,
  "rois": [
    {"name": "dig1", "type": "digit", "x": 266, "y": 120, "w": 18, "h": 32},
    {"name": "ana1", "type": "analog", "x": 172, "y": 238, "w": 80, "h": 80,
     "min_angle": 0, "max_angle": 0, "min_value": 0, "max_value": 10, "ccw": false}
  ]
}
```

- `mirror` — flips the camera frame left-right (mirrored/reflected
  image) before anything else.
- `rotation` — degrees, clockwise, applied after the mirror. All
  coordinates are in this mirrored and rotated view.
- `rois` — up to 16, most significant position first. Any size from 4
  to 2048 px: each crop is rotated bilinearly and resized to
  its model's input with stb_image_resize2 (Mitchell down, Catmull-Rom
  up). Names become the TFTP file suffix.
- Analog windows should be square and centered on the needle's pivot.
  The model returns the needle angle in degrees (0 = up, clockwise);
  `min_angle`/`max_angle` are where the scale starts and ends (equal =
  full turn), `min_value`/`max_value` what it reads there, `ccw` for
  counterclockwise dials. A 0–10 utility dial is `0, 0, 0, 10`; a gauge
  from 0 at 7:30 to 200 at 4:30 is `225, 135, 0, 200`. A needle in the
  dead zone of a partial scale snaps to the nearer end. The web UI sets
  these optically: **Add point** and click marks on the dial whose
  values you know (two or more; a middle point fixes the direction on
  sweeps wider than half a turn) — no model needed. Alternatively
  **Add dial**'s reading-based calibration reads the needle angle (via
  `GET /roi/angle`) while you type what the gauge shows, at two
  different needle positions. Clicking more than two scale points
  stores them as intermediate `scale_points` and the firmware
  interpolates piecewise between all of them (two-point linear when
  none are stored), which corrects mark-spacing distortion across the
  dial face.
- `decimals` — how many of the last positions are after the decimal
  point. A dial above another dial takes the digit consistent with the
  one below it; the lowest position keeps its fraction. A single analog
  window reads its mapped value directly.
- Analog `decimals` (per-dial, optional, 0–2, default off) — fractional
  decimal places this dial itself contributes beyond its place value.
  The highest-place dial with `decimals` > 0 becomes the least
  significant reading position: windows below it are ignored, and the
  published precision becomes that dial's places plus its own decimals
  (a single gauge at 1× with `decimals: 2` publishes two places). Off by
  default, so existing digit+sub-dial meters are unchanged.

**`GET /config`** — the current rotation, decimals, ROIs,
post-processing settings and the non-secret MQTT/TFTP fields,
for the UI.

**`GET /roi/preview?i=<index>&resized=<0|1>`** — JPEG of saved window
`index` from a fresh frame: its native crop, or resized to what its
model sees.

**`GET /roi/angle?i=<index>`** — reads saved window `index` from a fresh
frame and returns the model's raw output and confidence
(`{"angle": 123.4, "confidence": 0.93}`), used by the 2-point dial
calibration. Dial windows only (`400` otherwise). Unlike `/classify`
it does not touch the last-reading state, so calibration captures
can't perturb post-processing.

## Sensor zoom

**`POST /camera/zoom`** — `{"zoom": 2.0, "x": 0.5, "y": 0.5}` crops the
camera to a 4:3 window, like AI-on-the-edge-device. The sensor is set to
a smaller framesize (so the DMA matches) and `set_res_raw` windows the
active area to exactly that size, output bit-for-bit (no upscaling).
`x`/`y` (0..1, default 0.5 = centered) move the window across the full
frame. Step values map to standard 4:3 sizes — 1× is the full 2048×1536
array downscaled to UXGA, **1.28× is a native 1600×1200 crop (lossless,
sharper than 1×)**, and 2× / 2.56× / 3.2× / 6.4× are native 1024×768 /
800×600 / 640×480 / 320×240 windows (XGA / SVGA / VGA / QVGA) — so zooming
never upscales and shrinks the decode buffer. It's applied when the camera
next powers up, and it changes the view geometry: re-mark the windows
after changing it.

## Post-processing

**`POST /postprocess/set`** — gates each reading against the last
accepted one. Only that single value is kept (in NVS), never a history.
All gates default off; changes take effect on the next read.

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

- `check_digit_increase` — rollover check: a higher digit may only step
  up once the position below it crossed 9→0. 117.5 cannot become 118.5
  while the tenths still read .5, and a missed step-up is corrected
  (117.0 becomes 118.0 when the tenths did roll over).
- `use_previous` — reject a change larger than `max_rate` (0 = off) and
  a decrease unless `allow_negative_rate`; changes within
  `change_rate_threshold` (0 = off) keep the previous value, damping
  last-digit jitter. A mid-roll "N" digit is also filled from the
  previous reading's digit at that position.
- `pre_value_age_s` — discard a stored reading older than this at
  startup (0 = never), e.g. after the device sat powered off.

A rejected read keeps the previous value: that is what MQTT publishes,
with the reason in the `error` entity, and the baseline does not move.
The full state is in `GET /classify` (`accepted`, `postprocess`,
`raw_value`).

**`POST /prevalue/set`** — `{"value": 117.3}` seeds the previous/last
accepted reading by hand (the Overview's *Previous value* field), e.g.
the meter's value at install, so the first reading is gated against a
real baseline instead of starting from nothing. Persisted like an
accepted reading.

## MQTT (standalone readings)

MQTT is the primary output — the device works completely standalone with
MQTT enabled and TFTP disabled (no TFTP server or extra infrastructure
needed).

**`POST /mqtt/set`**

```json
{
  "enabled": true,
  "host": "192.168.1.10",
  "port": 1883,
  "username": "",
  "password": "",
  "meter_type": "water",
  "unit": ""
}
```

`host` and `port` (1–65535) are only required when `enabled` is `true` —
setting `enabled: false` disables MQTT even with an empty host. An empty
`password` keeps the stored one. `meter_type` is the one
parameter that tells Home Assistant what the reading is, so it lands in
the Energy/Water/Gas dashboard with long-term statistics without any
manual entity setup:

| `meter_type` | `device_class` | `state_class` | default unit |
|---|---|---|---|
| `water` (default) | `water` | `total_increasing` | `m³` |
| `gas` | `gas` | `total_increasing` | `m³` |
| `energy` | `energy` | `total_increasing` | `kWh` |
| `power` | `power` | `measurement` | `W` |
| `none` | — | `measurement` | — |

`unit` is an optional override of the default unit; ASCII `m3`/`ft3` are
normalized to Home Assistant's `m³`/`ft³`. The device publishes one
retained topic per value under `watermeter/` — the topic scheme, the
`unique_id`s (`watermeter-<metric>`) and the Home Assistant device
(`watermeter`, model `Meter Digitizer`) of an AI-on-the-edge meter
digitizer. An existing installation therefore keeps its device and its
17 entities (`value`, `raw`, `error`, `timestamp`, `json`, the two
rates, `uptime`, `freeMem`, `wifiRSSI`, `CPUtemp`, `interval`, `IP`,
`MAC`, `hostname`, `fwVersion`, `status`) instead of getting a second
one. `value` carries `meter_type`'s device class, state class and unit;
discovery also carries an `origin` block naming the firmware.

Every read republishes all values while the broker is connected: the
accepted value, the previous one when post-processing rejected the read,
or the last accepted value when the windows didn't compose into a
reading. `watermeter/main/error` reports what each read did, e.g.
`N filled - Read: 11N.432 - Published: 117.432`, `Rollover - Read:
118.432 - Published: 117.432`, `Neg. Rate - Read: 11.432 - Published:
117.2932`, or `no error` when nothing fired. `watermeter/status` is
`connected`, and the retained last will sets it to `disconnected`, so
Home Assistant marks the entities unavailable when the device drops off.
`watermeter/main/changeabsolut` carries the delta since the last
accepted reading (it has no entity of its own). Saving restarts the
device.

| Topic | Retained payload |
|---|---|
| `watermeter/main/value` | Accepted (or last accepted) reading |
| `watermeter/main/raw` | Raw composed reading, including mid-roll `N` |
| `watermeter/main/error` | Post-processing status (`no error` or reason) |
| `watermeter/main/timestamp` | ISO-8601 UTC timestamp of the reading |
| `watermeter/main/json` | Combined JSON summary |
| `watermeter/main/changeabsolut` | Delta since last accepted reading |
| `watermeter/main/rate_per_time_unit` | Rate per hour |
| `watermeter/main/rate_per_digitization_round` | Delta per round |
| `watermeter/status` | `connected` (LWT: `disconnected`) |
| `watermeter/{uptime,freeMem,wifiRSSI,CPUtemp,interval,IP,MAC,hostname,fwVersion}` | Device diagnostics |

## TFTP image upload (optional)

Off by default and not required for standalone MQTT deployments. When
disabled, the firmware skips per-window JPEG encoding on periodic reads.

**`POST /tftp/set`**

```json
{
  "enabled": true,
  "host": "192.168.1.10",
  "port": 69,
  "remote_dir": "meters"
}
```

`host` and `port` (1–65535) are only required when `enabled` is `true`.

After every successful reading, the device uploads via TFTP write
requests (plain UDP: no login, no encryption — LAN only) the full
camera frame exactly as captured and every window's crop at its native
size after rotation, before the resize to the model — the
same kind of image AI-on-the-edge-device logs per ROI. The server is
just a store; the device writes the images and does nothing else with
them. They land as
`<remote_dir>/<device-id>_<unixtime>_<seq>_full.jpg` for the frame and
`<remote_dir>/<read>_<window name>_<device-id>_<unixtime>_<seq>.jpg` for each
crop, relative to the server's TFTP root. The reading leads the crop's name
because that is its label: digits as `0`-`9` or `N`, dials as the value with
one decimal (`5.9_ana2_...`), the same convention the AI-on-the-edge log used,
so a folder of crops is a labelled dataset without a second file. The server
must allow writes and the directory must already exist (e.g.
`tftpd-hpa --create`; dnsmasq's built-in TFTP is read-only). Uploads
are best-effort. Saving restarts the device. Like MQTT, enabling TFTP
also starts the autonomous 60s read cycle.

## Maintenance mode and model update

**`POST /maintenance/set`**

```json
{"enabled": true}
```

Suspends readings: the periodic task idles and `GET /classify`
answers 503. Required before a model upload. RAM-only — any reboot
returns to normal mode.

**`POST /model/update?slot=<digit|analog>`** — raw `.tflite` bytes as
the request body (not JSON).

```bash
curl -u admin:<password> --data-binary @dials_0002_s3_q.tflite \
  "http://<device-ip>/model/update?slot=analog"
```

The file is streamed into the slot (16-byte length header + bytes,
header written last), checked for the `TFL3` identifier, and the device
reboots. At boot each slot's model is memory-mapped, verified as a
flatbuffer, loaded and checked against the slot's contract; if that
fails the device logs why and runs without it, and `GET /info` shows it
as rejected. A bad upload is recovered by uploading again, never by
reflashing. The uploaded file must:

- fit its flash slot (768KB digit, 1.75MB analog)
- take input `[1, H, W, 1 or 3]`, int8 or float32,
  fed raw 0–255 pixel values — put any normalization inside the model
- digit slot: exactly 11 outputs (0–9 + "N"); dial slot: exactly 2
  outputs (sin, cos). Logits are fine.
- use only these ops: `Conv2D`, `DepthwiseConv2D`, `MaxPool2D`,
  `AveragePool2D`, `Mean`, `FullyConnected`, `Softmax`, `Reshape`,
  `Pack`, `StridedSlice`, `Shape`, `Add`, `Mul`, `Pad`,
  `Concatenation`, `Quantize`, `Dequantize`, `Logistic`, `Relu`,
  `Relu6`, `LeakyRelu`, `HardSwish`

Each model's tensor arena is sized to exactly what it needs, in PSRAM.

## Firmware update (OTA)

**`POST /ota`** — a raw app image (the `.bin` from `idf.py build`, not
the merged factory image) as the request body. Requires maintenance mode.

```bash
curl -u admin:<password> --data-binary @build/esp32-s3-meter.bin \
  "http://<device-ip>/ota"
```

The image streams into the app slot that is not running, then the device
reboots into it. The bootloader keeps it only if the new firmware gets far
enough to serve the web UI (it marks itself valid in `app_main`);
otherwise the next reset rolls back to the previous image. `GET /info`
reports the running slot as `partition` (`ota_0` or `ota_1`). The endpoint
only exists once the two-slot partition table has been flashed over
serial.

## Reading the device

**`GET /classify`** — runs a reading right now.

```json
{
  "value": 123.4567,
  "raw_value": 124.4567,
  "raw_text": "12N.4567",
  "accepted": false,
  "postprocess": "rate_too_high",
  "error": "Rate too high - Read: 124.4567 - Published: 123.4567",
  "confidence": 0.94,
  "rois": [
    {"name": "dig1", "type": "digit", "raw": 1.0, "value": 1.00, "confidence": 0.99},
    {"name": "ana1", "type": "dial", "raw": 256.7, "value": 7.13, "confidence": 0.97}
  ]
}
```

`value` is `null` when a digit is mid-roll ("N") and there is no
previous reading to fill it from. `raw` is the model's output — the
digit, or the needle angle in degrees — and `value` what the window
contributes after its scale. `confidence` is the lowest window's.
`409` means no windows are saved or
a window's model is missing.

`raw_text` is the reading as read with any "N" kept (`11N.432`);
`raw_value` is the composed value before post-processing; `postprocess`
is why it was rejected (or `accepted`/`baseline`/`unchanged`) and `error`
the same one-line status the HA `error` entity shows. On a rejection
`value` is the last accepted reading.

**`GET /last_frame`** — returns the full-frame JPEG cached in PSRAM from
the most recent read (`200 image/jpeg`), or `204 No Content` before the
first read since boot. Never wakes the camera or blocks on an in-flight
read; used by the Overview page for instant initial display.

**`GET /status`** — the Overview's data: the last completed read (no
camera wake, never blocks on an in-flight read), the reading before it,
and cheap system info.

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
  "uptime_s": 20159, "heap_internal": 63124, "heap_psram": 7336876,
  "rssi": -50, "cpu_temp_c": 54.0
}
```

`has_read` is false before the first successful read and the value
fields are then `null`. `previous_value` is the post-processing baseline:
the last accepted reading, or the one seeded with `POST /prevalue/set`
(`null` when there is none). `read_at` is Unix seconds (`0` with no
clock). `rssi`/`cpu_temp_c` are omitted when unavailable.

**`GET /info`** — detected sensor, running app slot and the active models.

```json
{"sensor": "OV3660", "partition": "ota_0",
 "models": {"digit": {"source": "uploaded", "width": 30, "height": 48}, "analog": {"source": "none"}}}
```

A model's `source` is `uploaded`, `none`, or `none (uploaded model rejected)`.
Once the camera has run, an `exposure` object adds the last
auto-exposure state (`rows`, `vts_rows`, `gain_x`, `night_mode`).
