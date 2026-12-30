---
icon: lucide/scale
---

# Licenses

The project is licensed under the [GNU General Public License v3.0 or later](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/blob/main/LICENSE). An additional permission under Section 7 allows linking with Espressif's prebuilt `esp_new_jpeg` library and distributing the resulting firmware.

## Third-party components

| Component | License | Source |
|---|---|---|
| ESP-IDF | Apache-2.0 | <https://github.com/espressif/esp-idf> |
| esp32-camera | Apache-2.0 | <https://github.com/espressif/esp32-camera> |
| esp-tflite-micro | Apache-2.0 | <https://github.com/espressif/esp-tflite-micro> |
| esp-nn | Apache-2.0 | <https://github.com/espressif/esp-nn> |
| esp-mqtt | Apache-2.0 | <https://github.com/espressif/esp-mqtt> |
| cJSON | MIT | <https://github.com/DaveGamble/cJSON> |
| esp_new_jpeg (prebuilt) | Espressif MIT (Espressif chips only) | <https://components.espressif.com/components/espressif/esp_new_jpeg> |
| stb_image_resize2 v2.18 | MIT / Public Domain | <https://github.com/nothings/stb> |
| PyTorch / litert-torch (training) | BSD-3-Clause / Apache-2.0 | <https://pytorch.org>, <https://github.com/google-ai-edge/litert-torch> |
| FW Grotesk (Mona Sans, this site) | OFL-1.1 | <https://github.com/github/mona-sans> |

`stb_image_resize2.h` is included in the repository unchanged. The other firmware components are fetched at build time and pinned in `dependencies.lock`.
