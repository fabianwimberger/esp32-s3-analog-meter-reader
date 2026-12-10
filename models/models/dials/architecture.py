"""Dial (pointer-angle) architecture: 0-100 steps on the full circle.

I/O contract follows the ESP32-S3 firmware: square x square x 3 input in NHWC, 2 outputs
that encode the needle angle as sin/cos (common/scale100.py), decoded on-device via atan2.
The model predicts the angle; mapping an angle to a reading is per-dial firmware config.
"""

from __future__ import annotations

import torch
from torch import nn

from common.scale100 import NB_OUTPUTS
from common.torch_train import keras_style_init


class DialCNN(nn.Module):
    def __init__(
        self,
        input_shape: tuple[int, int, int],
        filters: tuple[int, ...],
        dense_units: int,
    ) -> None:
        super().__init__()
        channels, height, width = input_shape
        self.stem = nn.BatchNorm2d(channels, eps=1e-3, momentum=0.01)
        blocks: list[nn.Module] = []
        in_channels = channels
        for out_channels in filters:
            blocks += [
                nn.Conv2d(in_channels, out_channels, 3, padding=1, bias=False),
                nn.BatchNorm2d(out_channels, eps=1e-3, momentum=0.01),
                nn.ReLU(inplace=True),
                nn.MaxPool2d(2),
            ]
            in_channels = out_channels
        self.features = nn.Sequential(*blocks)
        flat = in_channels * (height // 2 ** len(filters)) * (width // 2 ** len(filters))
        self.flatten = nn.Flatten(1)
        # dense1/dense2 stay named: the L2 term applies to those two kernels only.
        self.dense1 = nn.Linear(flat, dense_units)
        self.dense2 = nn.Linear(dense_units, 64)
        self.activation = nn.ReLU(inplace=True)
        self.dropout = nn.Dropout(0.3)
        self.out = nn.Linear(64, NB_OUTPUTS)
        keras_style_init(self)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        x = self.features(self.stem(x))
        # Flatten in H, W, C order, which is what the firmware and the Keras model use.
        x = self.flatten(x.permute(0, 2, 3, 1))
        x = self.dropout(self.activation(self.dense1(x)))
        return self.out(self.activation(self.dense2(x)))


def cnn_s1(input_shape: tuple[int, int, int]) -> nn.Module:
    """Largest: 635k params at 32x32x3, ~1.2M at 48x48x3. s1 is biggest, s4 smallest."""
    return DialCNN(input_shape, filters=(32, 64, 128), dense_units=256)


def cnn_s2(input_shape: tuple[int, int, int]) -> nn.Module:
    """197k params."""
    return DialCNN(input_shape, filters=(32, 64, 64), dense_units=128)


def cnn_s3(input_shape: tuple[int, int, int]) -> nn.Module:
    """172k params."""
    return DialCNN(input_shape, filters=(16, 32, 64, 128), dense_units=128)


def cnn_s4(input_shape: tuple[int, int, int]) -> nn.Module:
    """164k params, smallest."""
    return DialCNN(input_shape, filters=(16, 32, 64), dense_units=128)


ARCHITECTURES = {"s1": cnn_s1, "s2": cnn_s2, "s3": cnn_s3, "s4": cnn_s4}
