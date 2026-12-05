# Board: xiao_s3_sense

Seeed Studio XIAO ESP32-S3 Sense. ESP32-S3R8 (dual-core LX7 @ 240MHz), 8MB
Octal-SPI PSRAM, 8MB flash, onboard camera (OV2640 or OV3660 by production batch; only the OV3660
is supported), onboard microSD, LiPo charge circuit.

GPIO budget is tight: the camera alone uses 14 of the S3's GPIOs internally
via the Sense expansion board's B2B connector. Of the castellated edge
pins, D0/D1/D3 drive the illumination LEDs and D4/D5 the optional I2C RTC;
see `docs/hardware.md`.

Adding a second board: create `boards/<name>/board.c` + `include/board.h`
(plain source, no `CMakeLists.txt` of its own -- `components/board/` wraps
whichever `boards/<name>/` the `BOARD` variable points at), then build with
`idf.py -DBOARD=<name> build`.
