---
icon: lucide/life-buoy
---

# Troubleshooting

## A test read fails

The serial log (`idf.py monitor`) names the reason.

- **`409`: no reading windows saved, or a model is missing.** Mark windows and [upload both models](getting-started.md#3-upload-the-models). `GET /info` shows which models are loaded.
- **`500`: a window lies outside the frame** after rotation or zoom. Move it inwards.

A window's **Preview** shows its crop and what the model sees.

## The reading is `null` or does not change

A digit wheel caught mid-turn reads as "N". Without a previous value to fill it from, `/classify` returns `null`, MQTT keeps the last value and `error` says `No value`. The next read, a minute later, normally settles. A reading that stays like this means a digit window sits between two digits, so center it.

With post-processing on, a jump larger than `max_rate` or a decrease is rejected and the previous value is published. `GET /classify` shows the reason in `postprocess` and the read value in `raw_value`. A one-off misread corrects itself.

## The reading is confidently wrong

The firmware contains no model, so check that the shipped [models](getting-started.md#3-upload-the-models) are the ones uploaded. For dials, check that the window is centered on the pivot and that the scale's start and end sit on the right marks (the lines on the live view).

## WiFi does not connect

At start the device tries the saved network for 2 minutes and then opens its access point again (`esp32-s3-meter-<macsuffix>`, `http://192.168.4.1/`). The page asks for the admin password (user `admin`) if one is set, and replaces only the WiFi settings. After 5 minutes with nobody connected, the device restarts and tries the network again, so it recovers by itself after a power cut. Once connected, dropped links are retried without limit.

With the board on USB, `python tools/provision.py` sets new credentials and keeps them only if they connect. The serial log shows the WiFi error as `disconnected (reason N)`.

## I forgot the admin password

Erase the flash with `idf.py erase-flash` and flash again.

!!! warning

    This also erases all settings and both uploaded models.

## Camera not detected

[`GET /info`](api.md#get-info) reports the sensor detected at boot. `unknown` means no
OV3660 answered: either the board carries an OV2640 (older XIAO Sense
batches; not supported), or the FPC cable isn't fully seated — the
connector's latch is easy to leave half-open. The web UI still starts without a camera; only the live view
and readings fail. The camera is off between readings by design — the
live view takes ~4s to start while it wakes up.

## Dark images

The LEDs are only on while the camera is — open the live view to judge
them, and check their wiring (see [Hardware](hardware.md)).

## Model upload failed or the device reads with the old model

A wrong file (no `TFL3` identifier, or too large) is refused and the old
model stays. An interrupted upload leaves the slot empty, because the length
header is only written once the whole file is in flash. The slot is reported
as rejected in `GET /info` when an upload is written fine but won't load: corrupt
flatbuffer, an op the firmware doesn't include, an unsupported
input/output shape, or a model in the wrong slot (a digit model in the
analog slot or vice versa). The boot log's `classifier` and
`flow_controller` lines name the reason. Recovery is uploading a fixed
model in maintenance mode; no serial reflash needed. Supported ops and
shapes are listed under [Maintenance and models](configuration.md#maintenance-and-models).

## TFTP upload fails

Uploads are best-effort by design — a failure logs a warning on the
serial console but never fails the reading. Common causes: unreachable
host or wrong port (default 69), a server that disallows writes
(`tftpd-hpa` needs `--create`, dnsmasq's built-in TFTP is read-only),
or a `remote_dir` that doesn't exist yet (TFTP cannot create
directories — create it on the server first). Check the `net_tftp` log
lines for which step failed (resolve, WRQ, a DATA block, or the final
acknowledgment). TFTP has no login and no encryption — only use it on a
LAN you trust.
