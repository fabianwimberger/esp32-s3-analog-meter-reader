"""Firmware-exact resize: a numpy port of stb_image_resize2's uint8 linear API.

The ESP32-S3 firmware runs `stbir_resize_uint8_linear` (v2.18) on every ROI crop, so the
model must be trained on exactly those pixels (`firmware_resize2`).

The filter is picked per axis: Catmull-Rom on an axis that grows, Mitchell widened by
the shrink factor on an axis that shrinks, and an unchanged axis is copied. Edges are
clamped, math is linear float with one final rounding. No TF or Pillow filter reproduces
it: TF cannot pick the filter per axis, does not widen Mitchell unless `antialias=True`,
and re-filters the untouched axis when resizing one axis at a time.
"""

from __future__ import annotations

from functools import cache

import numpy as np

F = np.float32


def _catmull_rom(x: np.ndarray) -> np.ndarray:
    x = np.abs(x)
    near = 1 - x * x * (F(2.5) - F(1.5) * x)
    far = 2 - x * (4 + x * (F(0.5) * x - F(2.5)))
    return np.where(x < 1, near, np.where(x < 2, far, F(0))).astype(F)


def _mitchell(x: np.ndarray) -> np.ndarray:
    x = np.abs(x)
    near = (16 + x * x * (21 * x - 36)) / 18
    far = (32 + x * (-60 + x * (36 - 7 * x))) / 18
    return np.where(x < 1, near, np.where(x < 2, far, F(0))).astype(F)


@cache
def _axis_weights(in_size: int, out_size: int) -> np.ndarray:
    """(out_size, in_size) float32 filter matrix for one axis, clamped edges folded in."""
    if in_size == out_size:
        return np.eye(out_size, dtype=F)

    scale = F(out_size) / F(in_size)
    weights = np.zeros((out_size, in_size), dtype=F)

    if scale > 1:
        # Growing: each output pixel takes a normalized Catmull-Rom over its inputs.
        radius = F(2) * scale
        for o in range(out_size):
            center = F(o) + F(0.5)
            in_center = center / scale
            first = int(np.floor((center - radius) / scale + 0.5))
            last = int(np.floor((center + radius) / scale - 0.5))
            taps = np.arange(first, last + 1)
            coeffs = _catmull_rom(in_center - (taps.astype(F) + F(0.5)))
            coeffs = coeffs * (F(1) / coeffs.sum(dtype=F))
            np.add.at(weights[o], np.clip(taps, 0, in_size - 1), coeffs)
        return weights

    # Shrinking: every input pixel -- including clamped virtual ones in the margin --
    # spreads a Mitchell widened by 1/scale over the outputs, then each output's
    # weights are normalized to sum to 1.
    radius = F(2) / scale
    margin = int(np.ceil(F(4) / scale)) // 2
    spread = np.zeros((out_size, in_size + 2 * margin), dtype=F)
    for n in range(in_size + 2 * margin):
        in_center = F(n - margin) + F(0.5)
        out_center = in_center * scale
        first = int(np.floor((in_center - radius) * scale + 0.5))
        last = int(np.floor((in_center + radius) * scale - 0.5))
        outs = np.arange(max(first, 0), min(last, out_size - 1) + 1)
        spread[outs, n] = _mitchell((outs.astype(F) + F(0.5)) - out_center) * scale
    spread *= F(1) / spread.sum(axis=1, dtype=F, keepdims=True)
    virtual = np.clip(np.arange(in_size + 2 * margin) - margin, 0, in_size - 1)
    np.add.at(weights.T, virtual, spread.T)
    return weights


def _resize(image: np.ndarray, width: int, height: int) -> np.ndarray:
    x = image.astype(F) / F(255)
    # Horizontal pass first, in the same order as stbir.
    x = np.einsum("ow,hwc->hoc", _axis_weights(image.shape[1], width), x)
    x = np.einsum("oh,hwc->owc", _axis_weights(image.shape[0], height), x)
    return np.floor(np.clip(x, 0, 1) * F(255) + F(0.5)).astype(np.uint8)


def firmware_resize2(image: np.ndarray, width: int, height: int) -> np.ndarray:
    """uint8 HxWxC -> uint8 height x width x C, stb_image_resize2 v2.18."""
    return _resize(image, width, height)
