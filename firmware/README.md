# Firmware

ESP-IDF firmware of the [ESP32-S3 analog meter reader](../README.md). User documentation is on the [documentation site](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/), design notes are in [ARCHITECTURE.md](ARCHITECTURE.md), and the components are listed in [components/README.md](components/README.md).

## Build and Flash

```bash
# once: ESP-IDF v6.1.1
git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
~/esp/esp-idf/install.sh esp32s3
. ~/esp/esp-idf/export.sh

idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

| Build option | Default | Description |
|---|---|---|
| `BOARD` (CMake cache variable) | `xiao_s3_sense` | Board directory under `boards/` |
| `IDF_TARGET` | `esp32s3` | Set with `idf.py set-target esp32s3` |

## Test

Host unit tests, no board needed:

```bash
cd test/host
idf.py --preview set-target linux
idf.py build
./run.sh
```

## License

[GPL-3.0-or-later](LICENSE) with a Section 7 linking exception for `esp_new_jpeg`. [Third-party licenses](https://fabianwimberger.github.io/esp32-s3-analog-meter-reader/project/licenses/).
