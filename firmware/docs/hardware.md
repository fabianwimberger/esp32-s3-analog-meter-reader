---
icon: lucide/cpu
---

# Hardware

## Reference board

The [Seeed XIAO ESP32-S3 Sense](https://www.seeedstudio.com/XIAO-ESP32S3-Sense-p-5639.html):

- ESP32-S3R8: dual-core Xtensa LX7 @ 240MHz, 8MB Octal-SPI PSRAM, 8MB flash
- Camera: **OV3660 only.** Seeed has shipped the Sense with an OV2640
  or an OV3660 depending on the production batch; this firmware supports
  the OV3660 and reports any other sensor as not detected
- Onboard microSD slot, LiPo charge circuit, PDM microphone (unused by
  this project)
- Needs permanent USB power: the firmware is always-on

## Camera

The OV3660 is a 3MP sensor with a fixed-focus lens. That lens is glued
at a focus distance too far for close-up meter reading. The field-proven
fix, from the AI-on-the-edge-device community, is to carefully break the
lens barrel's retaining glue and rotate it to refocus to roughly 10cm.

To check which sensor a board has before installing it, flash it and
open [`GET /info`](api.md#get-info): `sensor` reads `OV3660`, or `unknown` for an
unsupported one.

The camera is powered only while needed — for a reading (about 4s of
settling, then one frame) or while the web UI's live view is open — so
the sensor stays cool between readings.

## Meter holder

A parametric 3D-printable [analog meter holder](https://3d.fabianwimberger.at/analog-meter-holder/)
fits the XIAO ESP32-S3 Sense: measure your dial and enter it on the page
before printing. GND and the LED pins route through the hood, and the
camera seat can shift towards or away from USB to suit the flex cable.
Matte black filament suppresses stray light but also absorbs the LEDs'
bounced light; check glare in the live view before fixing the camera.

## Pin map

From `boards/xiao_s3_sense/include/board.h`:

| Function | GPIO(s) |
|---|---|
| Status LED (active-low) | 21 |
| Camera XCLK / SIOD / SIOC | 10 / 40 / 39 |
| Camera D0-D7 | 15, 17, 18, 16, 14, 12, 11, 48 |
| Camera VSYNC / HREF / PCLK | 38 / 47 / 13 |
| Onboard microSD slot CLK / CMD / D0 (unused by firmware) | 7 / 9 / 8 |
| External I2C SDA / SCL (D4 / D5) | 5 / 6 |
| Illumination LED 1 / 2 / 3 (D0 / D1 / D3) | 1 / 2 / 4 |

D2 (GPIO3) is left free on purpose: it is an ESP32-S3 strapping pin.
D6/D7 (GPIO43/44) are UART0, which prints the ROM boot log. D8–D10 are
wired to the microSD slot on the Sense board.

## Illumination LEDs

Meter cabinets are dark and the XIAO has no flash LED, so the firmware
switches three LEDs: all on while the camera is powered, off otherwise,
no dimming.

LEDs with a built-in resistor rated for 3–6V connect directly: pin
(D0/D1/D3) to the LED's +, − to GND. At 3.3V they run at the low end of
their range, so they are dimmer than on 5V; keep each under ~20mA, the
GPIO's drive limit.

Bare LEDs, or LEDs you want at full brightness from 5V, need a
logic-level N-MOSFET (e.g. AO3400A) per LED — a white LED needs ~3V,
which a 3.3V GPIO can't reliably supply with a series resistor:

![Circuit: 5V through a resistor and the LED to the drain of an N-channel MOSFET, source to GND. The GPIO drives the gate through 100 Ω, and 100 kΩ from the gate to GND keeps the LED off at reset](images/led-circuit-light.svg#only-light)
![Circuit: 5V through a resistor and the LED to the drain of an N-channel MOSFET, source to GND. The GPIO drives the gate through 100 Ω, and 100 kΩ from the gate to GND keeps the LED off at reset](images/led-circuit-dark.svg#only-dark)

Size the resistor for the LED's current, e.g. (5V − 3.1V) / 20mA ≈
100Ω for a white 20mA LED. Take 5V from the XIAO's 5V pin (USB VBUS).

## Optional: PCF8563 real-time clock

Wire a PCF8563 breakout to the external I2C bus (GPIO5 = SDA, GPIO6 =
SCL, plus 3.3V and GND). The firmware probes for it once WiFi is connected. If present, it sets the
system time right away, which helps before SNTP has answered or when it never
can, for example in a basement with WiFi but no internet. SNTP corrects the
clock once it succeeds.

## GPIO budget

The camera module alone uses 14 of the ESP32-S3's GPIOs internally via
the Sense expansion board's B2B connector. Of the castellated edge
pins, the I2C bus takes D4/D5 and the LEDs D0/D1/D3, leaving D2
(strapping) and the UART/microSD pins — little room for more
peripherals without freeing the microSD lines.
