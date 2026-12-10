# watermeter models

Training pipelines for the two int8 TFLite models the ESP32-S3 meter reader loads: `gendigits` (digit wheels, 11-class `0`–`9` + `N`) and `gendials` (analog sub-dials, sin/cos needle angle). Both train exclusively on procedurally generated meter crops with firmware-exact preprocessing.

The I/O contract matches `firmware/components/classifier_decode`: 11 outputs for the digit slot, 2 sin/cos outputs for the analog slot.

## Shipped Models

| Slot | Model | Input | Output | Size |
| --- | --- | --- | --- | --- |
| Digit | `models/digits/output/gendigits_0005_s2_q.tflite` | `30×48×3` int8 | 11-way (`0`–`9` + `N`) | 178 KiB |
| Analog | `models/dials/output/gendials3_s2_q.tflite` | `48×48×3` int8 | 2 (`sin`, `cos`) | 363 KiB |

All exported models pass `verify_firmware_ops` using only the ops registered in `firmware/components/classifier/classifier.cc`.

## Layout

- `common/` — shared utilities: image loading and label parsing (`data.py`), PyTorch training and int8 TFLite export (`torch_train.py`, `torch_export.py`), firmware-exact `stb_image_resize2` resampling (`resize.py`), capture-group splitting (`split.py`), evaluation (`evaluate.py`), naming (`naming.py`), and 0–100 sin/cos angle scaling (`scale100.py`).
- `scripts/generate_digits.py` & `scripts/train_gendigits.py` — procedural digit-wheel renderer (36 font families, cylindrical drum shading, in-frame aperture clipping, glare/blur/noise disturbances) and int8 trainer/exporter.
- `scripts/render_dials_v2.py` & `scripts/train_gendials_v2.py` — procedural analog-dial renderer (20 dial styles, 13 needle geometries, angle-exact homography, dome/shadow/glare/haze disturbances) and int8 trainer/exporter.
- `tests/` — `pytest` suite covering generators, firmware-exact resize golden data, and dataset splitting.

## Commands

```sh
# generate synthetic digit crops and train/export the int8 model
.venv/bin/python scripts/generate_digits.py --out ../datasets/digits/generated
.venv/bin/python scripts/train_gendigits.py

# generate synthetic dial crops and train/export the int8 model
.venv/bin/python scripts/render_dials_v2.py --out ../datasets/dials/generated
.venv/bin/python scripts/train_gendials_v2.py

# tests and lint
.venv/bin/python -m pytest
.venv/bin/ruff check .
```

## License

GNU General Public License v3.0 or later — see [LICENSE](LICENSE).
