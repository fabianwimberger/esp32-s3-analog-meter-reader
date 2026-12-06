# common

Shared utilities used by both model families.

- `data.py` - labeled-image loading, filename-to-label parsing (digit leading char, dial
  steps/degrees), resize to the model input via `resize.py`.
- `resize.py` - numpy port of the firmware resize (`firmware_resize2` = stb_image_resize2
  v2.18) - see "Resize filter" below.
- `augmentation.py` - shared RandomZoom/Rotation/Contrast/Brightness pipeline, plus the
  photometric-only variant for digits and angle-aware rotation for dials.
- `tflite_export.py` - float + int8 export. Fixed-batch-size conversion (avoids a dynamic-batch op
  incompatibility - see `environment.md`), dense-layer per-channel-quantization workaround for ESP32,
  output-shape verification against the firmware's 2/11-output contract.
- `naming.py` - `<type>_<version>_<size>[_q].tflite` filename convention (parse/build).
- `cli.py` - shared `train.py` argparse scaffolding (`--version`, `--size`, `--data-dir`, ...).
- `scale100.py` - 0-100 sin/cos encoding and decode for the dial family.
- `split.py` - persisted capture holdout (`group_holdout_manifest.json`, regenerate only by
  deleting it): all crops of one shot stay on one side.
- `evaluate.py` - firmware-faithful decode + accuracy metrics for both output shapes
  (2 = dial angle, 11 = digit class).
- `gpu.py` - `set_memory_growth` so TF doesn't preallocate all VRAM for these tiny models.

## Resize filter

The ESP32-S3 firmware runs `stbir_resize_uint8_linear` (resize2 v2.18) on every ROI crop,
and the models are trained on exactly those pixels (`firmware_resize2`). The filter is
picked per axis - **Catmull-Rom** on an axis that grows, **Mitchell** widened by the
shrink factor on an axis that shrinks, clamped edges, never nearest-neighbor - and an
unchanged axis is copied. `resize.py` ports exactly that: against the compiled C it is off
by one level on ~1 in 100k pixels (float summation order), and `tests/test_resize2.py`
pins it to C output.

TF's `MITCHELLCUBIC`, used before, was off by a mean 1.3 levels on digit crops (they are
enlarged, where the firmware uses Catmull-Rom) and 4 levels on dial crops (shrunk, where
TF doesn't widen the filter without `antialias=True`; 40% of pixels off by more than 2).
