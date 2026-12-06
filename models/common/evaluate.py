"""Firmware-faithful evaluation for any .tflite file.

Decode mirrors the ESP32-S3 firmware's `classifier_decode.c`, keyed on output count:
11 -> digit (argmax; index 10 is N/NaN), 2 -> dial (atan2 of the sin/cos pair). The
firmware reports dial degrees; `scale` re-expresses that on the model's own circle (100
steps for the dial family) so predictions and labels share a unit.

Does not replicate time-series post-processing (rate checks etc.) - out of scope for a
per-crop accuracy comparison.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from ai_edge_litert.interpreter import Interpreter


@dataclass
class EvalResult:
    model_path: Path
    n: int
    mean_abs_error: float
    accuracy_within_0_1: float
    accuracy_within_0_2: float
    predictions: np.ndarray
    labels: np.ndarray


def _decode_analogue(output: np.ndarray, scale: float) -> float:
    f1, f2 = output[0], output[1]
    result = math.fmod(math.atan2(f1, f2) / (2 * math.pi) + 2, 1)
    return result * scale


def _decode_class(output: np.ndarray) -> float:
    return float(np.argmax(output))


def _quantize_input(image: np.ndarray, details: dict) -> np.ndarray:
    """0-255 pixels to the input tensor's own scale/zero point, as the firmware's LUT does."""
    if details["dtype"] != np.int8:
        return np.expand_dims(image, axis=0).astype(details["dtype"])
    scale, zero_point = details["quantization"]
    quantized = np.round(image / scale) + zero_point
    return np.clip(quantized, -128, 127).astype(np.int8)[np.newaxis, ...]


def _dequantize_output(output: np.ndarray, details: dict) -> np.ndarray:
    if details["dtype"] != np.int8:
        return output
    scale, zero_point = details["quantization"]
    return (output.astype(np.float32) - zero_point) * scale


def _predict_one(interpreter: Interpreter, image: np.ndarray, scale: float) -> tuple[float, bool]:
    """Returns (value, circular) - digits are classes, dials are angles on a circle."""
    input_details = interpreter.get_input_details()[0]
    output_details = interpreter.get_output_details()[0]

    interpreter.set_tensor(input_details["index"], _quantize_input(image, input_details))
    interpreter.invoke()
    output = _dequantize_output(interpreter.get_tensor(output_details["index"])[0], output_details)

    n_outputs = output.shape[-1]
    if n_outputs == 2:
        return _decode_analogue(output, scale), True
    if n_outputs == 11:
        return _decode_class(output), False
    raise ValueError(f"unrecognized output shape: {n_outputs} units (firmware knows 2 and 11)")


def _finish(
    model_path: Path,
    predictions: np.ndarray,
    labels: np.ndarray,
    full_scale: float,
    circular: bool,
) -> EvalResult:
    errors = np.abs(predictions - labels)
    if circular:
        # Dial values wrap (predicting 99.9 for a true 0.1 is a 0.2 error, not 99.8).
        # Digit classes do not: 0 and 10 are different classes, not neighbours.
        errors = np.minimum(errors, full_scale - errors)
    tol = full_scale / 100.0  # one 0-100 step on the dials, exact class match on digits
    return EvalResult(
        model_path=model_path,
        n=len(labels),
        mean_abs_error=float(np.mean(errors)),
        accuracy_within_0_1=float(np.mean(errors <= tol)),
        accuracy_within_0_2=float(np.mean(errors <= 2 * tol)),
        predictions=predictions,
        labels=labels,
    )


def evaluate(
    model_path: Path, images: np.ndarray, labels: np.ndarray, scale: float = 10.0
) -> EvalResult:
    """images must already be resized to whatever the model's input tensor expects."""
    interpreter = Interpreter(model_path=str(model_path))
    interpreter.allocate_tensors()
    results = [_predict_one(interpreter, img, scale) for img in images]
    predictions = np.array([value for value, _ in results])
    circular = results[0][1] if results else False
    return _finish(model_path, predictions, labels, full_scale=scale, circular=circular)


def evaluate_paths(
    model_path: Path,
    image_paths: list[Path],
    labels: np.ndarray,
    scale: float = 10.0,
    resize=None,
) -> EvalResult:
    """Reads the model's own input shape and resizes each image to it - lets two models
    being compared use different input resolutions without the caller having to know
    either model's shape. `resize` defaults to the firmware's resize2 (common/resize.py).
    """
    from common.data import (
        load_images,  # local import: avoids a hard tf dependency for pure-decode use
    )
    from common.resize import firmware_resize2

    if resize is None:
        resize = firmware_resize2

    interpreter = Interpreter(model_path=str(model_path))
    interpreter.allocate_tensors()
    input_shape = interpreter.get_input_details()[0]["shape"]
    height, width, channels = input_shape[1], input_shape[2], input_shape[3]

    images = load_images(image_paths, (height, width, channels), resize)
    results = [_predict_one(interpreter, img, scale) for img in images]
    predictions = np.array([value for value, _ in results])
    circular = results[0][1] if results else False
    return _finish(model_path, predictions, labels, full_scale=scale, circular=circular)
