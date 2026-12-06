from __future__ import annotations

import re
from dataclasses import dataclass

_PATTERN = re.compile(
    r"^(?P<model_type>[a-z][a-z0-9]*(?:-[a-z0-9]+)?)[_-](?P<version>\d+)[_-](?P<size>s\d)"
    r"(?P<quantized>_q)?\.tflite$"
)


@dataclass(frozen=True)
class ModelName:
    model_type: str
    version: int
    size: str
    quantized: bool

    def filename(self) -> str:
        suffix = "_q" if self.quantized else ""
        return f"{self.model_type}_{self.version:04d}_{self.size}{suffix}.tflite"


def parse(filename: str) -> ModelName:
    match = _PATTERN.match(filename)
    if not match:
        raise ValueError(
            f"filename does not match <type>_<version>_<size>[_q].tflite: {filename!r}"
        )
    return ModelName(
        model_type=match.group("model_type"),
        version=int(match.group("version")),
        size=match.group("size"),
        quantized=match.group("quantized") is not None,
    )


def build(model_type: str, version: int, size: str, quantized: bool) -> str:
    return ModelName(
        model_type=model_type, version=version, size=size, quantized=quantized
    ).filename()
