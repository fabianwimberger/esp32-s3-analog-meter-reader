"""Train and export the synthetic-only digit-wheel classifier (`gendigits`).

Reuses the repository's existing PyTorch + ROCm training and litert-torch int8 export
pipeline (`models.digits.architecture`, `common.torch_train`, `common.torch_export`,
`common.resize.firmware_resize2`, `common.split.get_or_create_group_holdout`) without
modifying any shared files or `models/models/digits/train.py`'s CLI.

Exports `gendigits_<version>_<size>.tflite` and `gendigits_<version>_<size>_q.tflite`
into `models/models/digits/output/` and verifies the ESP32-S3 firmware op list and
11-class output shape.

Usage:
    .venv/bin/python scripts/train_gendigits.py \
        --version 1 --size s2 --data-dir ../datasets/digits/generated --seed 42
"""

from __future__ import annotations

import logging
import sys
from collections import Counter
from collections.abc import Iterator
from pathlib import Path

import numpy as np
import torch
from torch import nn

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from common.cli import train_arg_parser
from common.data import digit_leading_char_label, list_labeled_paths, load_images
from common.naming import build as build_filename
from common.resize import firmware_resize2
from common.split import get_or_create_group_holdout
from common.torch_export import (
    export_float,
    export_int8,
    verify_firmware_ops,
    verify_output_shape,
)
from common.torch_train import (
    build_optimizer,
    cap_vram,
    count_parameters,
    fit,
    generator,
    photometric,
    seed_everything,
    select_device,
    to_nchw,
)
from models.digits.architecture import ARCHITECTURES, NB_CLASSES

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("gendigits.train")

INPUT_SHAPE = (48, 30, 3)  # NHWC firmware contract (height, width, channels)
MODEL_TYPE = "gendigits"
MODELS_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUTPUT_DIR = MODELS_ROOT / "models" / "digits" / "output"
DEFAULT_DATA_DIR = MODELS_ROOT.parent / "datasets" / "digits" / "generated"


def _epoch_batches(
    x: torch.Tensor,
    y: torch.Tensor,
    batch_size: int,
    augment,
) -> Iterator[tuple[torch.Tensor, torch.Tensor]]:
    # CPU randperm: ROCm rejects a CUDA generator for randperm.
    order = torch.randperm(len(x)).to(x.device)
    for start in range(0, len(x), batch_size):
        index = order[start : start + batch_size]
        features = x[index]
        if augment is not None:
            features = augment(features)
        yield to_nchw(features), y[index]


def _run_holdout(
    model: nn.Module,
    x: torch.Tensor,
    y: torch.Tensor,
    batch_size: int,
    loss_fn: nn.Module,
) -> tuple[torch.Tensor, float]:
    model.eval()
    predictions = []
    total = 0.0
    with torch.no_grad():
        for start in range(0, len(x), batch_size):
            logits = model(to_nchw(x[start : start + batch_size]))
            predictions.append(logits.argmax(dim=1))
            total += float(loss_fn(logits, y[start : start + batch_size])) * min(
                batch_size, len(x) - start
            )
    return torch.cat(predictions), total / len(x)


def _evaluate(
    model: nn.Module,
    x: torch.Tensor,
    y: torch.Tensor,
    batch_size: int,
    loss_fn: nn.Module,
) -> tuple[float, dict[str, float]]:
    predictions, loss = _run_holdout(model, x, y, batch_size, loss_fn)
    acc = float((predictions == y).float().mean())
    recalls = [
        float((predictions[y == k] == k).float().mean())
        for k in range(NB_CLASSES)
        if torch.any(y == k)
    ]
    return loss, {"acc": acc, "bal_acc": float(np.mean(recalls))}


def main() -> int:
    parser = train_arg_parser("Train the synthetic-only digit-wheel classifier", default_size="s2")
    parser.add_argument(
        "--label-smoothing",
        type=float,
        default=0.02,
        help="CrossEntropyLoss label smoothing to prevent overconfidence on synthetic textures",
    )
    parser.add_argument(
        "--calib-samples",
        type=int,
        default=400,
        help="Representative training images used for int8 PT2E calibration",
    )
    parser.set_defaults(
        optimizer="adadelta",
        lr=1.0,
        epochs=120,
        batch_size=64,
        patience=20,
        data_dir=DEFAULT_DATA_DIR,
        output_dir=DEFAULT_OUTPUT_DIR,
    )
    args = parser.parse_args()

    device = select_device()
    cap_vram(args.vram_limit_gb)
    seed_everything(args.seed)
    gen = generator(device, args.seed)

    log.info("Listing labeled synthetic images from %s", args.data_dir)
    all_paths, all_labels = list_labeled_paths(args.data_dir, label_parser=digit_leading_char_label)
    if not all_paths:
        raise SystemExit(f"no labeled images found under {args.data_dir}")

    train_paths, holdout_paths = get_or_create_group_holdout(all_paths, args.data_dir)
    if args.include_holdout:
        log.warning(
            "--include-holdout: training on all %d images including holdout", len(all_paths)
        )
        train_paths = all_paths

    label_by_path = dict(zip(all_paths, all_labels, strict=True))
    train_counts = Counter(int(label_by_path[p]) for p in train_paths)
    holdout_counts = Counter(int(label_by_path[p]) for p in holdout_paths)
    log.info(
        "Split: %d train, %d holdout (train per class: %s)",
        len(train_paths),
        len(holdout_paths),
        dict(sorted(train_counts.items())),
    )
    log.info("Holdout per class: %s", dict(sorted(holdout_counts.items())))

    log.info("Loading and firmware-resizing images to %s ...", INPUT_SHAPE)
    x_train = load_images(train_paths, INPUT_SHAPE, firmware_resize2)
    x_holdout = load_images(holdout_paths, INPUT_SHAPE, firmware_resize2)
    y_train = np.array([label_by_path[p] for p in train_paths], dtype=np.int64)
    y_holdout = np.array([label_by_path[p] for p in holdout_paths], dtype=np.int64)

    x_train_gpu = torch.from_numpy(x_train).to(device)
    y_train_gpu = torch.from_numpy(y_train).to(device)
    x_holdout_gpu = torch.from_numpy(x_holdout).to(device)
    y_holdout_gpu = torch.from_numpy(y_holdout).to(device)

    input_shape = (INPUT_SHAPE[2], INPUT_SHAPE[0], INPUT_SHAPE[1])  # C, H, W
    model = ARCHITECTURES[args.size](input_shape, NB_CLASSES).to(device)
    log.info("Model %s: %d parameters", args.size, count_parameters(model))

    loss_fn = nn.CrossEntropyLoss(label_smoothing=args.label_smoothing)
    eval_loss_fn = nn.CrossEntropyLoss()
    optimizer = build_optimizer(args.optimizer, model.parameters(), args.lr)
    scheduler = torch.optim.lr_scheduler.ReduceLROnPlateau(
        optimizer, mode="min", factor=0.8, patience=3, min_lr=1e-5
    )

    args.output_dir.mkdir(parents=True, exist_ok=True)
    checkpoint_path = args.output_dir / f"{MODEL_TYPE}_{args.version:04d}_{args.size}_best.pt"

    def augment(features: torch.Tensor) -> torch.Tensor:
        # Photometric only: preserves strict edge-containment labels.
        return photometric(features, gen, contrast=0.15, brightness=0.15)

    def epoch_batches() -> Iterator[tuple[torch.Tensor, torch.Tensor]]:
        return _epoch_batches(x_train_gpu, y_train_gpu, args.batch_size, augment)

    def evaluate() -> tuple[float, dict[str, float]]:
        return _evaluate(model, x_holdout_gpu, y_holdout_gpu, args.batch_size, eval_loss_fn)

    history = fit(
        model,
        loss_fn,
        epoch_batches,
        evaluate,
        optimizer,
        scheduler,
        epochs=args.epochs,
        patience=args.patience,
        checkpoint_path=checkpoint_path,
        log=log,
    )

    predictions, val_loss = _run_holdout(
        model, x_holdout_gpu, y_holdout_gpu, args.batch_size, eval_loss_fn
    )
    accuracy = float((predictions == y_holdout_gpu).float().mean())
    recalls = [
        float((predictions[y_holdout_gpu == k] == k).float().mean())
        for k in range(NB_CLASSES)
        if torch.any(y_holdout_gpu == k)
    ]
    log.info(
        "Generated holdout (%d images): accuracy %.4f, balanced accuracy %.4f "
        "(best epoch %d, val_loss %.4f)",
        len(holdout_paths),
        accuracy,
        float(np.mean(recalls)),
        history["best_epoch"],
        val_loss,
    )

    float_path = args.output_dir / build_filename(
        MODEL_TYPE, args.version, args.size, quantized=False
    )
    int8_path = args.output_dir / build_filename(
        MODEL_TYPE, args.version, args.size, quantized=True
    )
    export_float(model, input_shape, float_path)
    export_int8(model, input_shape, x_train, int8_path, num_samples=args.calib_samples)

    verify_output_shape(float_path, NB_CLASSES)
    verify_output_shape(int8_path, NB_CLASSES)
    verify_firmware_ops(float_path)
    verify_firmware_ops(int8_path)
    log.info("Exported %s and %s", float_path, int8_path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
