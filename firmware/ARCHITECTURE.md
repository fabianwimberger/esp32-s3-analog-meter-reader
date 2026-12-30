# Architecture

## Stack

| Layer | Choice |
|---|---|
| SDK | ESP-IDF v6.1.1, native `idf.py`/CMake (no PlatformIO) |
| Target | ESP32-S3, reference board Seeed XIAO ESP32-S3 Sense |
| Camera driver | `espressif/esp32-camera`, powered only while needed; frames decoded with `espressif/esp_new_jpeg` |
| Inference | `espressif/esp-tflite-micro` with `espressif/esp-nn` kernels |
| Storage | NVS for config JSON and the last accepted reading; `models` flash partition with a digit and a dial slot for uploaded `.tflite` (no SD, no filesystem) |
| Web server | `esp_http_server` (native ESP-IDF component) |
| MQTT | `espressif/mqtt` (native `esp-mqtt`, Component Registry) with Home Assistant autodiscovery; InfluxDB/Webhook/Prometheus out of scope |
| Image upload | Plain TFTP over UDP (no auth, no encryption): full frame + every ROI crop as JPEG after each read |
| Firmware update | `POST /ota` streams into the spare 2MB app slot; dual-slot with bootloader rollback. The partition table itself is a one-time serial flash |
| Provisioning | Improv Serial over USB (web installer, `tools/provision.py`) or the setup SoftAP |
| Config | JSON (cJSON, Component Registry), NVS-backed; older documents decode through defaults |
| Auth | Optional HTTP Basic; off unless a password is set. Self-contained SHA-256 hash, no plaintext storage |
| Time | SNTP baseline; optional I2C RTC (PCF8563) for offline installs |
| Power | Always-on USB (no battery/deep-sleep support) |

Deliberate deviations from the obvious choices, all found by building:

- **Web server is `esp_http_server`, not ESPAsyncWebServer.** The latter
  is an Arduino library; using it would pull in `arduino-esp32` and pin
  ESP-IDF to 5.5, contradicting the v6.1 choice above.
- **No LittleFS.** The web UI is two small pages embedded via
  `EMBED_TXTFILES`; mutable state (config JSON) fits
  in NVS. LittleFS adds dependencies and partition complexity for no
  current need.
- **No Secure Boot, app image signing or flash encryption** — not even
  as an opt-in. OTA images are unsigned and accepted over the UI, which
  itself can run with no password at all (see Auth). The bootloader rolls
  back an image that never confirms itself, and a bad image is always
  recovered over serial.

## Board HAL

Each board is plain source under `boards/<name>/` (`board.c` +
`include/board.h`: pin map, LED helpers). `components/board/` is a
fixed-name wrapper whose `CMakeLists.txt` points at `boards/${BOARD}/`,
selected at build time:

```
idf.py -DBOARD=xiao_s3_sense build   # default
```

Every other component just declares `REQUIRES board` and gets whichever
board is selected. The indirection exists because ESP-IDF resolves
`REQUIRES` in an isolated pass without project variables — only
`components/board/`'s own `CMakeLists.txt` can see `${BOARD}`.

`boards/xiao_s3_sense/` is the only board at present; adding a board
means adding a `boards/<name>/` directory, never touching pipeline code.
The board also names the illumination LED pins (`BOARD_LIGHT_GPIOS`).

## Camera and illumination

`camera_sensor` supports the OV3660 only: it is the one esp32-camera
driver built (`sdkconfig.defaults`), so any other sensor fails init. It
probes the sensor once at boot, records it and powers the camera down
again. From then on the
camera runs only inside *sessions*: the first session powers it up with
the LEDs on and waits ~4s for auto exposure to settle (longer than
upstream's 2s `WaitBeforeTakingPicture`, to let night-mode exposure
integrate); the last one to end powers it down after an
optional linger. The periodic read lingers 0 (camera dark between reads,
so the sensor stays cool); interactive setup lingers 30s so consecutive
clicks don't each pay the wake-up. A camera that fails to initialize is
logged, not fatal.

`illumination` switches three LEDs on plain GPIOs — on or off, no
dimming. They are lit exactly while the camera is powered.

The web UI's live view polls `GET /capture` (plain JPEG, 3 fps) —
browsers stop re-decoding an off-document multipart image after the
first frame, so single responses are the reliable path inside a page.
Each poll holds a session, so the camera runs only while someone is
looking.

## Pipeline

```
Capture -> Rotate -> Resize -> Classify -> Compose -> Publish/Upload
                                                          |
                                                     MQTT / TFTP
```

- **Rotate**: all setup coordinates live in the *view* — the frame
  mirrored if set, then rotated clockwise by `rotation` about its center
  (width/height swap near 90/270). Each ROI is sampled through that
  affine map bilinearly (`image_warp_bilinear`, the equivalent of
  upstream's AntiAliasing rotation — never nearest-neighbor). A ROI that
  leaves the frame is an error, never a silent garbage crop.
  Pure C, host-tested.
- **Resize**: ROIs have any size; each crop is resized to its model's
  input by the vendored `stb_image_resize2` v2.18 (Mitchell when
  shrinking, Catmull-Rom when enlarging, an unchanged axis copied).
  The models are trained and validated against that filter pair via
  `common/resize.py`, a numpy port pinned to its C output.
- **Classify**: two models, one per slot: the digit slot reads an
  11-way head (0-9 + "N"), the dial slot a 2-output sin/cos head. The
  slot fixes the kind, so a model with the wrong output count, an
  unsupported op/shape or a bad flatbuffer is rejected at boot and
  reported in `/info` — never a boot loop, and never a fallback model
  trained on someone else's meter. Empty slot, no reading, stated as
  such. Inputs are raw 0–255 pixels (int8 or float32), outputs may be
  logits (softmaxed for the confidence). Digits decode to 0–9, the "N"
  class to no value. Needles decode to an angle in degrees (0 = up,
  clockwise), and each
  analog ROI maps that angle to its value through a per-ROI scale:
  min/max angle, min/max value, CCW, equal angles = full turn
  (`meter_reading`, host-tested).
- **Compose**: ROIs are the meter's positions, most significant first;
  the last `decimals` are after the point. A continuous position (dial)
  takes the digit consistent with the position below it — a needle just
  short of 3 while the lower dial shows 9.6 reads 2 —
  and the lowest position keeps its fraction, so a lone gauge reads its
  mapped value. Any "N" digit yields no reading for that cycle, unless a
  previous reading exists to supply the digit.
- **Post-process**: `meter_postprocess` (pure C, host-tested) gates the
  composed value against the *last accepted* reading. Only that one
  value is kept (plus its timestamp), in NVS, written only when it
  changes. All gates default off. The digit-increase ("rollover") check
  rejects a higher digit stepping up before the position below crossed
  9→0 (117.5 cannot become 118.5 while the decimals read .5), and adds
  the missing step when they did cross. `use_previous` then rejects a
  change larger than `max_rate`, a decrease unless `allow_negative_rate`,
  and holds the previous value for changes within
  `change_rate_threshold`; a stored value older than `pre_value_age_s`
  is discarded. A rejected read keeps the previous value and does not
  advance the baseline; the periodic publish sends the previous value.

Reads are serialized behind one mutex (the interpreters aren't
reentrant, and `/classify` can overlap the periodic read).

## Config, provisioning and the web UI

Device state is one `config_t` (`config_codec`, pure C + cJSON,
host-tested; schema v13: rotation, mirror, zoom, per-window place and
analog scale, up to 16 ROIs), persisted as JSON in an NVS blob
(`config_store`).
The composer takes each window's place directly, so the stored places
are the source of truth, not a derived index.

**Provisioning.** Two paths. Over USB, `improv` speaks Improv Serial on
the USB-Serial/JTAG port (also the console): the web installer asks for
WiFi right after flashing, and `tools/provision.py` does the same from a
terminal. Credentials are tested with `net_wifi_try` before they are
saved, so a typo never replaces a working network; on success the device
reports its URL and restarts. `improv_codec` (framing) is pure C and
host-tested. Over the air, no saved SSID boots an open SoftAP
(`esp32-s3-meter-<macsuffix>`) with one unauthenticated setup page at
`http://192.168.4.1/`: WiFi network (a list from `GET /scan`, typed
names still work) and password, and an optional admin password (8-63
chars if set). Submit hashes the password when given, saves, reboots
into STA. The AP runs in APSTA mode, so the STA side can scan and test
credentials meanwhile. `net_wifi` owns all of it. A configured SSID that won't connect within 2 minutes
of boot falls back to the same setup AP, so a typo'd password is fixed
over the air, never over serial. That fallback page requires the
existing password when one is set, and an empty field keeps it rather
than dropping it; with no client on it for 5 minutes the device restarts
and retries STA, so a router that merely came back late never strands
the meter. Once connected, the STA reconnects on every drop,
indefinitely. A lost admin password means an `idf.py erase-flash`.

**Auth.** Off by default: with no password set, every route is open and
`POST /auth/set` (the Connect page's Security form) turns a password on
or off. With one set, every route requires HTTP Basic Auth. `auth_codec`
(header parsing) and `auth` (SHA-256) are both pure C and host-tested;
`auth` reaches for no crypto library. Only the hash is stored. The app
as a whole (WiFi, tflite-micro, the esp-mqtt/esp-tls stack, the camera
driver) exceeds the stock 1MB app partition, hence the custom 2MB slot.

**Setup UI.** `web_ui` embeds two pages via `EMBED_TXTFILES`,
pre-gzipped at build time (`gzip_pages.py`). The app page draws the
live view rotated client-side (same view geometry as the firmware);
ROIs are dragged as boxes (digits) or from pivot to rim (dials, so the
pivot sits exactly in the crop's center, as the analog models expect),
dial scales are set by clicking the scale's marks or by the 2-point
calibration panel (`GET /roi/angle` reads the needle while the user
types the gauge's reading, twice; the two (angle, value) points become
min/max), and `POST /rois/set` saves rotation, decimals and ROIs
together. `GET /roi/preview` shows a ROI's native crop and
exactly what its model sees.

## MQTT and TFTP upload

MQTT and TFTP upload are the network integrations —
InfluxDB/Webhook/Prometheus are out of scope, not deferred.

`net_mqtt_payload` (pure C, host-tested) builds the HA discovery configs
and the flat values of the topic scheme an AI-on-the-edge meter
digitizer uses. `net_mqtt` publishes one retained topic per value under
`watermeter/` (the reading under `watermeter/main/`, the device metrics
directly under `watermeter/`), keyed by the old device's `unique_id`s
`watermeter-<metric>`, so an existing Home Assistant installation keeps
its `watermeter` device and all 17 entities when this firmware replaces
that device — no second device, no renamed entities. Discovery topics
are `homeassistant/sensor/watermeter/<metric>/config` and carry the
same device block (`identifiers ["watermeter"]`, model
`Meter Digitizer`), the `device_class` and `state_class` for the
configured meter type (`config_meter_*`: water/gas/energy as
`total_increasing`, power and none as `measurement`), a per-type
default unit and an `origin` block, so the reading entity drops into
the Energy/Water/Gas dashboard with long-term statistics and no manual
entity setup. The `error` entity reports every read — `no error`, or
the reasons that fired (`N filled`, `Rollover`, `Neg. Rate`,
`Rate too high`, `Jitter held`) with the raw read (the mid-roll "N"
preserved) and the published value. `watermeter/main/json` carries the
reading as the old device's string-only JSON blob, and
`watermeter/main/changeabsolut` the delta since the last accepted
reading. Every read publishes all values (the accepted one, the
previous one on a rejection, else the last accepted one) plus the
device metrics — uptime, free heap, RSSI, CPU temperature, interval,
IP, MAC, hostname, firmware version and `status`. On connect the same
values are republished from RAM, discovery goes out first, and the
previous firmware's own discovery configs and topics are blanked.
`status` is `connected`; the retained last will sets it to
`disconnected`. `net_mqtt` wraps `espressif/mqtt` and publishes
through `esp_mqtt_client_enqueue`, so the read path never waits on the
network; readings are skipped (not failed) while disconnected. Broker
settings via `POST /mqtt/set`; saving reboots since the client
initializes once at boot. The client only builds plain `mqtt://` URIs,
so esp-mqtt's SSL/WebSocket transports are disabled in
`sdkconfig.defaults`; `tcp_transport` still hard-requires esp-tls, so the
mbedtls/PSA stack stays linked regardless (see Auth).

`net_tftp` (ESP32-only, raw UDP sockets, no extra dependency) uploads,
per successful read, the full camera frame exactly as captured plus
every ROI crop at its native size after rotation — before the
resize, like upstream's logged ROI images. It is only a store: the
device writes images to the server and does nothing else with them.
Paths are
`<remote_dir>/<device-id>_<unixtime>_<seq>_full.jpg` and
`..._<roi name>.jpg` (`seq` counts up from a per-boot random start, so
names stay unique within one second and before SNTP has synced),
relative to the server's TFTP root; the directory must already exist
(TFTP cannot create directories) and the server must allow writes.
Block size is negotiated up to 1468 bytes (falls back to classic 512),
each block lockstep-acknowledged with timeouts and retries. Uploads are
best-effort (failures log, never fail the read); saving reboots, since
the settings are copied once at boot like MQTT's.

Reads publish autonomously every 60s (fixed cadence) once MQTT or TFTP
is enabled; otherwise reads are on-demand via `GET /classify`.

## Updates and time

**Updates.** `partitions.csv` has two equal 2MB app slots (`ota_0`,
`ota_1`) plus an `otadata` partition. `POST /ota` streams a `.bin` into
whichever slot is not running, `esp_ota_set_boot_partition` picks it, and
the bootloader rolls back if the new image never confirms itself — the
app marks a pending image valid once the web UI is up (see `app_main`),
and `GET /info` reports the running slot. There is no factory slot: with
empty `otadata` the bootloader boots `ota_0`, so the first serial flash
lands there, and switching partition tables is always one full serial
reflash. The app is built `-Os` (see `sdkconfig.defaults`) because two
slots must share the 8MB flash.

`models` is a 2.5MB data partition (custom subtype `0x40`, raw blob, not a
filesystem) holding the digit slot (768KB) then the analog slot (1.75MB),
sized for both heads with room to grow. Each slot is a 16-byte
length header + the `.tflite`, the header written last so an interrupted
upload reads as empty; 16 bytes keep the mmapped flatbuffer 16-byte
aligned for TFLite Micro.

**Time.** SNTP once STA connects. An optional PCF8563 on the board I2C
bus (GPIO5/6) seeds time at boot and is corrected from SNTP when it
succeeds. Optional hardware; nothing else depends on it.

## Host-based testing

Pure-logic components (no hardware) are unit-tested on the host via the
ESP-IDF `linux` target instead of only on a board:

```
cd test/host
idf.py --preview set-target linux
idf.py build
./run.sh
```

`test/host/CMakeLists.txt` pulls in individual component dirs
(`image_pipeline`, `classifier_decode`, `config_codec`, `auth`,
`auth_codec`, `net_mqtt_payload`, `meter_reading`, `meter_postprocess`,
`improv_codec`) —
not all of `components/`, since hardware-only components can't build for
host.
`run.sh` runs the binary under a timeout (the linux FreeRTOS port never
exits) and judges by Unity's OK/FAIL line.

`classifier`'s tflite-micro wrapper is esp32s3-only (its kernels don't
build for host); only the dispatch/decode math is host-tested.

## Memory discipline

Each model is planned once in a 1MB probe arena to learn its exact need,
then gets a PSRAM arena of that size: with the 64KB data cache, SRAM
arenas measured no faster, and internal RAM is what WiFi and the HTTP
server run short of. Model weights stay in flash (the mmapped model
partition); frames and crops live in PSRAM. Allocation
failure is a reported error path, not a crash. The httpd task runs on a 16KB stack and the read
task on 8KB: the read pipeline plus TFTP's packet buffers overflow
the 4KB defaults.

## Performance

Measured on the XIAO with a 9-window meter (5 digits, 4 dials): a warm
read takes ~2s, a periodic read with camera wake-up ~7s. What got it
there:

- CPU at 240MHz (IDF defaults to 160MHz).
- 64KB data cache with 64B lines: a conv layer's weights (~37KB) no
  longer thrash the cache while streaming from flash.
- Flash in QIO mode.
- `-O2` for `esp-tflite-micro` and `esp-nn` (top-level
  `CMakeLists.txt`), while the rest of the app stays `-Os` so both OTA
  slots fit.
- Frames are decoded with Espressif's SIMD `esp_new_jpeg`: ~0.3s for
  UXGA, where esp32-camera's TJpgDec path took ~1.3s.

Per window, inference is ~270ms (digit) and ~410ms (dial). In low
light most of the remaining capture time is the sensor's long
exposure, by design (see Camera and illumination).

`camera_sensor_capture` drops frames older than 2s: with
`CAMERA_GRAB_WHEN_EMPTY` the driver fills its buffers once and then
waits, so a camera lingering after setup clicks would otherwise hand a
read a frame from up to 30s earlier.

## Roadmap

Done: M0 scaffold/boot · M1 camera HAL + live view · M2 ROI geometry
(host-tested) · M3 inference + `flow_controller` +
`GET /classify` · M4 config/SoftAP/auth/web UI ·
M5 MQTT + HA discovery + 60s publish task · M6 dual-slot OTA + rollback,
SNTP/RTC · M7 docs site, CI, web installer,
release workflow · M8 multi-ROI with free-sized, resampled windows,
digit + dial model slots, needle-angle scales, camera power sessions,
illumination LEDs, live view.

Next: train both models on this meter's own crops and upload them.
