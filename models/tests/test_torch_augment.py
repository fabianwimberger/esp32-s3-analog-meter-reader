"""Pin the dial augmentation: the image and the sin/cos label must turn the same way."""

from __future__ import annotations

import numpy as np
import torch

from common.scale100 import decode, encode
from common.torch_train import photometric, rotate, rotate_with_label


def test_rotate_90_turns_the_top_dot_to_the_right() -> None:
    image = torch.zeros(1, 8, 8, 3)
    image[0, 1, 4] = 255  # dot above the middle
    label = torch.from_numpy(encode(np.array([10.0], dtype=np.float32)))

    rotated, new_label = rotate(image, label, torch.tensor([90.0]))

    row, column = divmod(int(rotated[0, :, :, 0].argmax()), 8)
    assert (row, column) == (4, 6), "clockwise rotation moves the top dot to the right"
    steps = float(decode(new_label.numpy())[0])
    assert abs(steps - 35.0) < 0.05, "90 degrees clockwise is 25 steps past 10"


def test_random_rotation_keeps_image_and_label_in_step() -> None:
    gen = torch.Generator().manual_seed(0)
    image = torch.zeros(4, 8, 8, 3)
    image[:, 1, 4] = 255
    label = torch.from_numpy(encode(np.array([0.0, 25.0, 50.0, 75.0], dtype=np.float32)))

    rotated, new_label = rotate_with_label(image, label, gen)

    assert rotated.shape == image.shape
    moved = np.abs(decode(new_label.numpy()) - decode(label.numpy()))
    assert np.all((moved <= 7.2 / 3.6 + 1e-3) | (moved >= 100 - 7.2 / 3.6 - 1e-3))


def test_photometric_stays_in_range() -> None:
    gen = torch.Generator().manual_seed(0)
    image = torch.full((2, 8, 8, 3), 128.0)
    jittered = photometric(image, gen, brightness=0.2)
    assert jittered.shape == image.shape
    assert float(jittered.min()) >= 0.0
    assert float(jittered.max()) <= 255.0
