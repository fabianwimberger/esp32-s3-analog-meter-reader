"""Digit-wheel classifier architecture: classes 0-9 plus 10 for N (no digit / clipped).

I/O contract follows the ESP32-S3 firmware: height x width x 3 input in NHWC (48 x 30 by
default), 11 raw logits decoded as an argmax on-device. Torch works in NCHW; the export
wraps the model so the file takes NHWC and stays free of layout transposes.
"""

from __future__ import annotations

import torch
from torch import nn

from common.torch_train import keras_style_init

NB_CLASSES = 11  # digits 0-9 plus class 10 for NaN (no digit visible)


def _block(in_channels: int, out_channels: int) -> nn.Sequential:
    # Conv -> BatchNorm -> ReLU allows folding BN into Conv weights at export time.
    return nn.Sequential(
        nn.Conv2d(in_channels, out_channels, 3, padding=1, bias=False),
        nn.BatchNorm2d(out_channels, eps=1e-3, momentum=0.01),
        nn.ReLU(inplace=True),
        nn.MaxPool2d(2),
        nn.Dropout(0.2),
    )


class DigitCNN(nn.Module):
    def __init__(
        self,
        input_shape: tuple[int, int, int],
        filters: int,
        dense_units: int,
        nb_classes: int = NB_CLASSES,
    ) -> None:
        super().__init__()
        channels, height, width = input_shape
        self.stem = nn.BatchNorm2d(channels, eps=1e-3, momentum=0.01)
        self.features = nn.Sequential(
            _block(channels, filters),
            _block(filters, filters),
            _block(filters, filters),
        )
        flat = filters * (height // 8) * (width // 8)
        self.flatten = nn.Flatten(1)
        self.head = nn.Sequential(
            nn.Dropout(0.4),
            nn.Linear(flat, dense_units),
            nn.ReLU(inplace=True),
            nn.Dropout(0.4),
            nn.Linear(dense_units, nb_classes),
        )
        keras_style_init(self)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        x = self.features(self.stem(x))
        # Flatten in H, W, C order, which is what the firmware and the Keras model use.
        return self.head(self.flatten(x.permute(0, 2, 3, 1)))


def cnn_s1(input_shape: tuple[int, int, int], nb_classes: int = NB_CLASSES) -> nn.Module:
    """Wider version of s2 (64 vs 32 filters, 384 vs 256 dense units). s1 = biggest variant."""
    return DigitCNN(input_shape, filters=64, dense_units=384, nb_classes=nb_classes)


def cnn_s2(input_shape: tuple[int, int, int], nb_classes: int = NB_CLASSES) -> nn.Module:
    return DigitCNN(input_shape, filters=32, dense_units=256, nb_classes=nb_classes)


ARCHITECTURES = {"s1": cnn_s1, "s2": cnn_s2}
