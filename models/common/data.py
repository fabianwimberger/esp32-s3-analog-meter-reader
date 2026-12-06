from __future__ import annotations

import re
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image

from common.resize import firmware_resize2

LabelParser = Callable[[str], float | None]
"""Takes a filename stem and returns the label, or None to skip the file."""


@dataclass
class LabeledImages:
    x: np.ndarray
    y: np.ndarray
    paths: list[Path]


def list_labeled_paths(
    input_dir: Path,
    label_parser: LabelParser,
    extensions: tuple[str, ...] = (".jpg", ".jpeg", ".png", ".bmp"),
) -> tuple[list[Path], list[float]]:
    """Walk input_dir and parse a label from each filename, without loading pixel data yet.

    Files where label_parser returns None are skipped (e.g. NaN markers a given model family excludes).
    """
    paths: list[Path] = []
    labels: list[float] = []
    for path in sorted(input_dir.rglob("*")):
        if path.suffix.lower() not in extensions:
            continue
        label = label_parser(path.stem)
        if label is None:
            continue
        paths.append(path)
        labels.append(label)
    return paths, labels


def load_images(
    paths: list[Path],
    input_shape: tuple[int, int, int],
    resize: Callable[[np.ndarray, int, int], np.ndarray] = firmware_resize2,
) -> np.ndarray:
    height, width, channels = input_shape
    x = np.empty((len(paths), height, width, channels), dtype=np.float32)
    for i, path in enumerate(paths):
        image = Image.open(path)
        if channels == 1:
            image = image.convert("L")
        elif channels == 3:
            image = image.convert("RGB")
        array = np.array(image, dtype=np.uint8)
        if channels == 1:
            array = np.expand_dims(array, axis=2)
        if array.shape[:2] != (height, width):
            # The resize the ESP32-S3 firmware applies to every ROI crop (common/resize.py).
            array = resize(array, width, height)
        x[i] = array.astype(np.float32)
    return x


def load_labeled_images(
    input_dir: Path,
    input_shape: tuple[int, int, int],
    label_parser: LabelParser,
    extensions: tuple[str, ...] = (".jpg", ".jpeg", ".png", ".bmp"),
    resize: Callable[[np.ndarray, int, int], np.ndarray] = firmware_resize2,
) -> LabeledImages:
    """Convenience wrapper: list + load in one call, no train/holdout split."""
    paths, labels = list_labeled_paths(input_dir, label_parser, extensions)
    x = load_images(paths, input_shape, resize)
    return LabeledImages(x=x, y=np.array(labels, dtype=np.float32), paths=paths)


def digit_leading_char_label(stem: str) -> float | None:
    """Digit convention: leading character is the label - '0'-'9', or 'N' for the
    no-digit/clipped class 10 (trainable, not excluded: the model is an 11-way classifier).
    """
    if not stem:
        return None
    # The predecessor firmware names a crop after its own class, and class 10 (no
    # digit) is written "10_main_dig5_...". Its leading character would read as a 1.
    if stem.split("_", 1)[0] == "10":
        return 10.0
    if stem[0] == "N":
        return 10.0
    if not stem[0].isdigit():
        return None
    return float(stem[0])


def digit_label_name(label: float, original: str) -> str:
    """Name for a hand-labelled copy: the class leads, so digit_leading_char_label reads
    it back. Class 10 (no digit) is written `N`, which is what the firmware calls it."""
    return f"{'N' if int(label) == 10 else int(label)}_{original}"


def tenths_decimal_label(stem: str) -> float | None:
    """Legacy dial labels: leading 'X.Y' (or bare 'X') is the 0-9.9 needle value."""
    if len(stem) >= 3 and stem[1] == "." and stem[2].isdigit():
        try:
            return float(stem[:3])
        except ValueError:
            return None
    if stem and stem[0].isdigit():
        return float(stem[0])
    return None


_DEG_PREFIX = re.compile(r"^(\d{1,3}(?:\.\d)?)deg_")
_PCT_PREFIX = re.compile(r"^(\d{1,3})pct_")


def percent_label(stem: str) -> float | None:
    """Dial label: `Kpct_` directly (100 integer steps), `DDDdeg_` as round(deg/3.6),
    or legacy tenths * 10. Names are transport; the model only ever sees 0-100."""
    pct_match = _PCT_PREFIX.match(stem)
    if pct_match:
        return float(int(pct_match.group(1)) % 100)
    deg_match = _DEG_PREFIX.match(stem)
    if deg_match:
        return float(round((float(deg_match.group(1)) % 360.0) / 3.6) % 100)
    tenths = tenths_decimal_label(stem)
    return float(round(tenths * 10.0) % 100) if tenths is not None else None
