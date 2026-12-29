---
icon: lucide/life-buoy
---

# Troubleshooting

## `GET /classify` fails or returns an error

Most classify failures come down to one of:

- **No reading windows saved (`409`)** — or a window uses a model slot
  that's empty (the digit slot and the dial slot each need an uploaded
  model). Mark windows in the web UI, upload both models (see
  [Getting Started](getting-started.md)); `GET /info` shows which models
  are loaded.
- **A window landed outside the frame** after rotation — rejected
  outright rather than silently filled, by design (see
  [Architecture](architecture.md)). Move the window inwards.

Check the device's serial log (`idf.py monitor`) — every rejection above
logs a specific reason. Use a window's **preview** in the web UI to see
its crop and exactly what its model sees.

## The reading is `null` or not published

A digit wheel caught mid-roll reads as "N"; that cycle publishes
`null` (Home Assistant shows *unknown*; images are still uploaded) and
the next one, a minute later, normally settles — unless post-processing has a previous reading
to fill that digit from. A reading that's consistently null means a
digit window sits on the gap between two digits — re-center it.

A reading can also be rejected by the post-processing gates: a jump
larger than `max_rate`, a decrease while negative rates are off, or a
digit stepping up before the position below rolled over. `GET /classify`
reports the reason (`postprocess`, with the composed `raw_value`), and
the previous value is kept and published, so a one-off misread
self-corrects.

## The reading is confidently wrong

Both slots load whatever model was uploaded; the firmware embeds none. A
slot whose upload was rejected, or never made, reports no reading for its
windows. Upload the shipped `.tflite` models from `models/` instead. For dials, check the window is centered on the
pivot and the scale's min/max angles sit on the right marks (the lines
drawn on the live view).

## WiFi won't connect

At boot the device retries the configured network for 2 minutes. If it
still isn't connected, it opens the setup access point again
(`esp32-s3-meter-<macsuffix>`, `http://192.168.4.1/`) so credentials
can be fixed over the air — no serial needed. This page asks for the
existing admin password (user `admin`) when one is set, and only replaces
the WiFi settings; everything else is kept. If nobody connects to that access
point for 5 minutes, the device restarts and tries the network again,
so after a power cut it recovers on its own once the router is back.
Once connected, dropped connections are retried indefinitely.

With the board on USB, `python tools/provision.py` sets new credentials
directly and only keeps them if they connect.

Check the serial log for the exact WiFi error
(`disconnected (reason N)`). To start over completely — e.g. a
forgotten admin password — erase the flash (`idf.py erase-flash`; this
also erases all settings and uploaded models) and reflash.

## Camera not detected

`GET /info` reports the sensor detected at boot. `unknown` means no
OV3660 answered: either the board carries an OV2640 (older XIAO Sense
batches; not supported), or the FPC cable isn't fully seated — the
connector's latch is easy to leave half-open. The web UI still starts without a camera; only the live view
and readings fail. The camera is off between readings by design — the
live view takes ~4s to start while it wakes up.

## Dark images

The LEDs are only on while the camera is — open the live view to judge
them, and check their wiring (see [Hardware](hardware.md)).

## Model upload failed or the device reads with the old model

A failed `POST /model/update` (interrupted upload, wrong file) leaves
the slot empty — the length header is only written once the whole file
is in flash. The same outcome, with the slot reported as rejected in
`GET /info`, when an upload is written fine but won't load: corrupt
flatbuffer, an op the firmware doesn't include, an unsupported
input/output shape, or a model in the wrong slot (a digit model in the
analog slot or vice versa). The boot log's `classifier` and
`flow_controller` lines name the reason. Recovery is uploading a fixed
model in maintenance mode; no serial reflash needed. Supported ops and
shapes are listed in [Configuration](configuration.md).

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
