import numpy as np
import pytest

from common.resize import firmware_resize2

# Same 5x4 grayscale ramp, and stb_image_resize2 v2.18's own output for it
# (compiled C, stbir_resize_uint8_linear) -- the resize the ESP32-S3 firmware
# applies to ROI crops.
_ROWS, _COLS = np.mgrid[0:4, 0:5]
_IMAGE = ((_COLS * 53 + _ROWS * 97 + 11) % 256).astype(np.uint8)[..., None]
_GOLDEN = {
    # Shrinking both axes: Mitchell widened by the shrink factor.
    (3, 2): [[83, 122, 135], [98, 115, 99]],
    # Growing both axes: Catmull-Rom.
    (9, 7): [
        [1, 18, 51, 80, 111, 150, 187, 220, 237],
        [34, 55, 95, 131, 155, 131, 117, 150, 171],
        [97, 117, 155, 200, 215, 100, 10, 45, 71],
        [179, 144, 86, 103, 135, 81, 45, 89, 117],
        [215, 140, 13, 7, 54, 89, 121, 147, 160],
        [104, 88, 62, 78, 114, 161, 172, 95, 49],
        [31, 54, 98, 130, 158, 207, 198, 59, 0],
    ],
    # Growing width, shrinking height: the filter is picked per axis.
    (8, 2): [[72, 79, 96, 136, 135, 99, 130, 161], [120, 94, 70, 105, 135, 144, 101, 63]],
    # Same size: resize2 copies an unchanged axis, it isn't re-filtered
    # (v0.97 blurred it -- that difference is the whole reason for the split).
    (5, 4): [
        [11, 64, 117, 170, 223],
        [108, 161, 214, 11, 64],
        [205, 2, 55, 108, 161],
        [46, 99, 152, 205, 2],
    ],
}


@pytest.mark.parametrize("size", list(_GOLDEN))
def test_matches_stb_image_resize2(size: tuple[int, int]) -> None:
    width, height = size
    out = firmware_resize2(_IMAGE, width, height)[..., 0].astype(int)
    # Float summation order differs from the C loops: at most one level, at rounding ties.
    assert np.abs(out - np.array(_GOLDEN[size])).max() <= 1


def test_unchanged_axis_is_copied() -> None:
    # One axis matches while the other scales: the same-size axis must be a
    # copy, not a blurred re-filter (resize2 vs v0.97).
    tall = np.arange(4 * 5 * 3, dtype=np.uint8).reshape(4, 5, 3)
    assert (firmware_resize2(tall, 5, 4) == tall).all()

    flat = np.full((40, 30, 3), 137, dtype=np.uint8)
    assert (firmware_resize2(flat, 12, 20) == 137).all()
