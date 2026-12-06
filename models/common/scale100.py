"""0-100 angle scale for the dial model.

One step is 3.6 degrees, up is 0, clockwise is positive. The sin/cos pair has no seam at
the 0/100 wrap, unlike a single direct output (99.9 vs 0.1 would look maximally wrong to
MSE). The firmware decodes the pair with atan2 and maps the angle to each dial's scale
(see models/dials/ANGLE.md).
"""

from __future__ import annotations

import numpy as np

NB_OUTPUTS = 2
FULL_SCALE = 100.0


def encode(values: np.ndarray) -> np.ndarray:
    angle = (np.asarray(values, dtype=np.float32) / FULL_SCALE) * 2 * np.pi
    return np.stack([np.sin(angle), np.cos(angle)], axis=-1).astype(np.float32)


def decode(outputs: np.ndarray) -> np.ndarray:
    f1, f2 = outputs[..., 0], outputs[..., 1]
    result = np.mod(np.arctan2(f1, f2) / (2 * np.pi) + 2, 1)
    return result * FULL_SCALE
