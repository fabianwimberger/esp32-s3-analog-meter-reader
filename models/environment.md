# Environment

## Setup

Python 3.12 via `uv`. Training and export run in PyTorch; the TFLite conversion is
`litert-torch` (the successor of `ai-edge-torch`).

```
uv python install 3.12
uv venv --python 3.12 .venv
uv pip install --python .venv/bin/python torch --index-url https://download.pytorch.org/whl/rocm7.0
uv pip install --python .venv/bin/python -e ".[dev]"
```

`torch` from PyPI is the CUDA build; the ROCm index is needed on an AMD host. PyTorch
bundles its own ROCm runtime, so the wheel does not have to match the system ROCm.
CPython 3.12 wheels exist for ROCm 6.4 (torch 2.8-2.9), 7.0 (2.10) and 10.0 (2.15); 10.1
has none for 3.12, and `litert-torch` needs torch < 2.15, so 7.0 is the newest usable
combination today.

## Why not TensorFlow

The family used to train in Keras. AMD's `tensorflow_rocm` wheels are tied to one ROCm
release (7.2.4) and this host runs a newer HIP stack, so the wheel segfaulted while
registering its fat binaries (`__hipRegisterFatBinary` -> comgr -> clang's offload
bundler) before the first op ran. TensorFlow has no ROCm support outside those wheels,
and pinning ROCm system-wide to satisfy it is not worth it. Training in torch also
removed the CPU bottleneck: 2.3 s/epoch against 27 s on the Keras CPU path.

## ESP32 op-resolver constraint

Firmware (`components/classifier/classifier.cc`) loads models through a fixed
`MicroMutableOpResolver`: Conv2D, MaxPool2D, Pack, StridedSlice, Shape, Reshape, FullyConnected,
Softmax, DepthwiseConv2D, AveragePool2D, Mean, Add, Mul, Quantize, Dequantize. A model with any
other op fails `AllocateTensors()` on-device with no further detail. The loader also requires
int8 input `[1,H,W,1|3]` and int8 output with the slot's count (11 for the digit slot, 2 for
the dial slot).

`common/torch_export.py` keeps the converter inside that list and verifies it after every
export (`verify_firmware_ops` fails the run on any foreign op). Three settings are load
bearing: `runtime_constant_folding=True`, or the conv weight layout rewrites stay as
`TRANSPOSE`; the linear+relu PT2E annotation, or a dense layer's relu becomes a standalone
`RELU`; and folding the input BatchNorm to mul+add, because the float path renders it with
`SUB`.

Verify any export's op list before deploying:
```python
from ai_edge_litert.interpreter import Interpreter
interp = Interpreter(model_path=path)
interp.allocate_tensors()
[op["op_name"] for op in interp._get_ops_details()]
```
