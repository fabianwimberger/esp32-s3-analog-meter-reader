"""Torch -> TFLite export, int8 weights, firmware-compatible op list.

The firmware loads every model through a fixed `MicroMutableOpResolver`
(firmware/components/classifier/classifier.cc): an op outside `FIRMWARE_OPS` makes
AllocateTensors() fail on-device with no further detail. Three things are needed to stay
inside that list:

- `runtime_constant_folding=True` folds the layout rewrites litert-torch inserts for the
  conv weights (OIHW -> OHWI) into the constants. Left alone they stay as TRANSPOSE ops.
- `_LinearReluQuantizer` folds a dense layer's relu into the layer's quantized region.
  PT2E has no linear+relu pattern (only conv has one), so the relu would otherwise end up
  as a standalone RELU op between a dequantize and a quantize.
- `fold_batch_norms` turns a BatchNorm that has no conv to fold into (the one on the model
  input) into mul + add, since the float path renders it with SUB.

The models are written NCHW (torch layout) and wrapped for NHWC file I/O: the firmware
takes `[1, H, W, 1|3]`, and the wrapper is also what lets the layout pass keep the whole
conv chain in NHWC without data transposes.
"""

from __future__ import annotations

import copy
import logging
from pathlib import Path

import numpy as np
import torch
from ai_edge_litert.interpreter import Interpreter

log = logging.getLogger(__name__)

FIRMWARE_OPS = frozenset(
    {
        "CONV_2D",
        "MAX_POOL_2D",
        "PACK",
        "STRIDED_SLICE",
        "SHAPE",
        "RESHAPE",
        "FULLY_CONNECTED",
        "SOFTMAX",
        "DEPTHWISE_CONV_2D",
        "AVERAGE_POOL_2D",
        "MEAN",
        "ADD",
        "MUL",
        "QUANTIZE",
        "DEQUANTIZE",
    }
)


class _Affine(torch.nn.Module):
    """Per-channel `x * scale + shift`, the folded form of a BatchNorm."""

    def __init__(self, scale: torch.Tensor, shift: torch.Tensor) -> None:
        super().__init__()
        self.register_buffer("scale", scale.view(1, -1, 1, 1))
        self.register_buffer("shift", shift.view(1, -1, 1, 1))

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return x * self.scale + self.shift


def fold_batch_norms(model: torch.nn.Module) -> torch.nn.Module:
    """Fold Conv2d+BatchNorm2d pairs into Conv2d weights, and replace remaining BN with affine.

    Adjacent Conv2d -> BatchNorm2d layers inside nn.Sequential are fused directly into the
    Conv2d weights and bias so no extra MUL/ADD ops remain between Conv and ReLU. Any
    standalone BatchNorm2d (such as the input stem) becomes a single per-channel MUL + ADD
    affine map, avoiding SUB/DIV/SQRT ops outside the firmware's resolver.
    """
    from torch.nn.utils.fusion import fuse_conv_bn_eval

    for module in model.modules():
        if not isinstance(module, torch.nn.Sequential):
            continue
        keys = list(module._modules.keys())
        for idx in range(len(keys) - 1):
            conv = module._modules[keys[idx]]
            bn = module._modules[keys[idx + 1]]
            if isinstance(conv, torch.nn.Conv2d) and isinstance(bn, torch.nn.BatchNorm2d):
                module._modules[keys[idx]] = fuse_conv_bn_eval(conv, bn)
                module._modules[keys[idx + 1]] = torch.nn.Identity()

    for name, module in list(model.named_modules()):
        if not name or not isinstance(module, torch.nn.BatchNorm2d):
            continue
        scale = module.weight / torch.sqrt(module.running_var + module.eps)
        shift = module.bias - module.running_mean * scale
        parent_name, _, child = name.rpartition(".")
        parent = model.get_submodule(parent_name) if parent_name else model
        setattr(parent, child, _Affine(scale.detach(), shift.detach()))
    return model


def _nhwc_model(model: torch.nn.Module, input_shape: tuple[int, int, int]):
    """Deep copy in eval mode, taking NHWC in the exported file for NCHW torch ops."""
    from litert_torch._convert.to_channel_last_io import to_channel_last_io

    channels, height, width = input_shape
    sample_args = (torch.zeros((1, height, width, channels), dtype=torch.float32),)
    folded = fold_batch_norms(copy.deepcopy(model).eval().cpu())
    return to_channel_last_io(folded, args=[0]), sample_args


def _convert(
    module: torch.nn.Module,
    sample_args: tuple[torch.Tensor, ...],
    output_path: Path,
    quant_config=None,
) -> None:
    import litert_torch

    edge_model = litert_torch.convert(
        module,
        sample_args,
        quant_config=quant_config,
        runtime_constant_folding=True,
    )
    output_path.parent.mkdir(parents=True, exist_ok=True)
    edge_model.export(str(output_path))

    # The firmware only takes NHWC [1, H, W, C]; the converter keeps the torch layout if
    # the NHWC wrapper is ever dropped, and nothing downstream would notice.
    expected = [1, *sample_args[0].shape[1:]]
    input_shape = list(Interpreter(model_path=str(output_path)).get_input_details()[0]["shape"])
    if input_shape != expected:
        raise ValueError(f"{output_path.name}: expected NHWC input {expected}, got {input_shape}")


def export_float(
    model: torch.nn.Module, input_shape: tuple[int, int, int], output_path: Path
) -> None:
    """input_shape is the torch layout: (channels, height, width)."""
    wrapped, sample_args = _nhwc_model(model, input_shape)
    _convert(wrapped, sample_args, output_path)


def _linear_relu_quantizer():
    from litert_torch.quantize import pt2e_quantizer
    from litert_torch.quantize.pt2e_quantizer_utils import (
        _mark_nodes_as_annotated,
        annotate_output_qspec,
        propagate_annotation,
    )

    class LinearReluQuantizer(pt2e_quantizer.PT2EQuantizer):
        def annotate(self, model):
            """Move a linear's output quant spec onto the relu that consumes it."""
            model = super().annotate(model)
            for node in model.graph.nodes:
                if node.target is not torch.ops.aten.linear.default:
                    continue
                annotation = node.meta.get("quantization_annotation")
                if annotation is None or annotation.output_qspec is None:
                    continue
                users = list(node.users)
                if len(users) != 1:
                    continue
                relu = users[0]
                if relu.target not in (
                    torch.ops.aten.relu.default,
                    torch.ops.aten.relu_.default,
                ):
                    continue
                if relu.meta.get("quantization_annotation") is not None:
                    continue
                annotate_output_qspec(relu, annotation.output_qspec)
                annotation.output_qspec = None
                _mark_nodes_as_annotated([node, relu])
            propagate_annotation(model)
            return model

    # Per channel: one scale per conv layer costs the dial model up to 2 degrees.
    config = pt2e_quantizer.get_symmetric_quantization_config(is_per_channel=True)
    return LinearReluQuantizer().set_global(config)


def export_int8(
    model: torch.nn.Module,
    input_shape: tuple[int, int, int],
    representative_data: np.ndarray,
    output_path: Path,
    num_samples: int = 100,
) -> None:
    """representative_data is (N, height, width, channels) 0-255, as loaded from disk."""
    from litert_torch.quantize.quant_config import QuantConfig
    from torchao.quantization.pt2e import quantize_pt2e

    wrapped, sample_args = _nhwc_model(model, input_shape)
    exported = torch.export.export(wrapped, sample_args).module()
    quantizer = _linear_relu_quantizer()
    prepared = quantize_pt2e.prepare_pt2e(exported, quantizer)

    # Random subset: the caller's array is sorted by path, and filenames start with the
    # label, so the first N samples would cover one class only. One at a time because the
    # exported module is traced with a fixed batch size of 1.
    rng = np.random.default_rng(0)
    count = min(num_samples, len(representative_data))
    picks = sorted(rng.choice(len(representative_data), count, replace=False))
    with torch.no_grad():
        for i in picks:
            prepared(torch.from_numpy(representative_data[i : i + 1].copy()))

    quantized = quantize_pt2e.convert_pt2e(prepared, fold_quantize=False)
    _convert(quantized, sample_args, output_path, QuantConfig(pt2e_quantizer=quantizer))


def verify_output_shape(tflite_path: Path, expected_output_units: int) -> None:
    interpreter = Interpreter(model_path=str(tflite_path))
    interpreter.allocate_tensors()
    actual = interpreter.get_output_details()[0]["shape"][-1]
    if actual != expected_output_units:
        raise ValueError(
            f"{tflite_path.name}: expected {expected_output_units} output units, got {actual} "
            "- firmware AutoDetect will misclassify this model type"
        )


def verify_firmware_ops(tflite_path: Path) -> None:
    interpreter = Interpreter(model_path=str(tflite_path))
    interpreter.allocate_tensors()
    ops = {op["op_name"] for op in interpreter._get_ops_details()} - {"DELEGATE"}
    unsupported = ops - FIRMWARE_OPS
    if unsupported:
        raise ValueError(
            f"{tflite_path.name}: ops the firmware resolver does not register: "
            f"{sorted(unsupported)}"
        )
    input_details = interpreter.get_input_details()[0]
    log.info(
        "%s: input %s %s, output %s %s, ops %s",
        tflite_path.name,
        list(input_details["shape"]),
        np.dtype(input_details["dtype"]).name,
        list(interpreter.get_output_details()[0]["shape"]),
        np.dtype(interpreter.get_output_details()[0]["dtype"]).name,
        sorted(ops),
    )
