"""Train and export the synthetic-only digit-wheel classifier (`gendigits`).

Uses `models.digits.architecture` with AdamW + linear warmup + cosine LR decay,
Exponential Moving Average (EMA) weights with BatchNorm recalibration, uint8 host
RAM storage (transferred per minibatch to GPU as float32), and rich online GPU
photometric/glare/haze/vignette/noise augmentations that strictly preserve the
0-clipped-pixels label boundary.

Exports `gendigits_<version>_<size>.tflite` and `gendigits_<version>_<size>_q.tflite`
into `models/models/digits/output/` and verifies the ESP32-S3 firmware op list and
11-class output shape.

Usage:
    .venv/bin/python scripts/train_gendigits.py \
        --version 5 --size s2 --data-dir ../datasets/digits/generated --seed 42
"""

from __future__ import annotations

import copy
import logging
import math
import sys
import time
from collections import Counter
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
    cap_vram,
    count_parameters,
    generator,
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


def _augment_batch_gpu(
    imgs_nhwc: torch.Tensor,
    gen: torch.Generator,
    grid_y: torch.Tensor,
    grid_x: torch.Tensor,
) -> torch.Tensor:
    """Rich online photometric/optical GPU augmentation preserving exact glyph bounds.

    Input/output: float32 NHWC in [0, 255]. No geometric shift/crop is applied so
    the strict 0-clipped-pixels label contract stays exact.
    """
    b = imgs_nhwc.shape[0]
    device = imgs_nhwc.device
    x = imgs_nhwc / 255.0

    # 1. Contrast + brightness + gamma jitter
    contrast = torch.empty((b, 1, 1, 1), device=device).uniform_(0.78, 1.24, generator=gen)
    bright = torch.empty((b, 1, 1, 1), device=device).uniform_(-0.12, 0.12, generator=gen)
    mean = x.mean(dim=(1, 2), keepdim=True)
    x = (x - mean) * contrast + mean + bright
    x = x.clamp(0.0, 1.0)

    gamma = torch.empty((b, 1, 1, 1), device=device).uniform_(0.78, 1.28, generator=gen)
    x = x.clamp(1e-4, 1.0).pow(gamma)

    # 2. Subtle per-channel AWB colour tint
    tint = torch.empty((b, 1, 1, 3), device=device).uniform_(0.90, 1.10, generator=gen)
    x = (x * tint).clamp(0.0, 1.0)

    # 3. Soft asymmetric LED glare spot (25% of batch; gentle so valid digits don't blur into N)
    glare_mask = (torch.rand((b, 1, 1, 1), device=device, generator=gen) < 0.25).float()
    gx = torch.empty((b, 1, 1), device=device).uniform_(-0.9, 0.9, generator=gen)
    gy = torch.empty((b, 1, 1), device=device).uniform_(-0.9, 0.9, generator=gen)
    gsig = torch.empty((b, 1, 1), device=device).uniform_(0.22, 0.50, generator=gen)
    gstr = torch.empty((b, 1, 1, 1), device=device).uniform_(0.04, 0.18, generator=gen)
    dist2 = (grid_x[None] - gx) ** 2 + (grid_y[None] - gy) ** 2
    spot = torch.exp(-dist2 / (2.0 * gsig**2)).unsqueeze(-1)
    x = (x + glare_mask * gstr * spot).clamp(0.0, 1.0)

    # 4. Mild patchy haze / contrast veil (18% of batch)
    haze_mask = (torch.rand((b, 1, 1, 1), device=device, generator=gen) < 0.18).float()
    haze_alpha = torch.empty((b, 1, 1, 1), device=device).uniform_(0.03, 0.12, generator=gen)
    haze_val = torch.empty((b, 1, 1, 1), device=device).uniform_(0.55, 0.90, generator=gen)
    x = x * (1.0 - haze_mask * haze_alpha) + (haze_mask * haze_alpha) * haze_val

    # 5. Soft edge vignetting (35% of batch)
    vig_mask = (torch.rand((b, 1, 1, 1), device=device, generator=gen) < 0.35).float()
    vig_str = torch.empty((b, 1, 1, 1), device=device).uniform_(0.06, 0.24, generator=gen)
    r2 = (grid_x[None] ** 2 + grid_y[None] ** 2).unsqueeze(-1)
    x = (x * (1.0 - vig_mask * vig_str * r2 * 0.5)).clamp(0.0, 1.0)

    # 6. Mild greyscale dropout (15% of batch — covers IR / night monochrome captures)
    grey_mask = (torch.rand((b, 1, 1, 1), device=device, generator=gen) < 0.15).float()
    lum = (0.299 * x[..., 0:1] + 0.587 * x[..., 1:2] + 0.114 * x[..., 2:3]).expand_as(x)
    x = x * (1.0 - grey_mask) + lum * grey_mask

    # 7. Additive Gaussian sensor noise
    noise_std = torch.empty((b, 1, 1, 1), device=device).uniform_(0.0, 0.035, generator=gen)
    noise = torch.randn(x.shape, device=device, generator=gen) * noise_std
    return (x + noise).clamp(0.0, 1.0) * 255.0


@torch.no_grad()
def _recalibrate_bn(
    model: nn.Module,
    x_train_u8: np.ndarray,
    batch_size: int,
    device: torch.device,
    max_batches: int = 80,
) -> None:
    """Recompute BatchNorm running stats on clean training crops (for EMA model)."""
    for m in model.modules():
        if isinstance(m, nn.BatchNorm2d):
            m.reset_running_stats()
            m.momentum = None  # exact cumulative moving average
    model.train()
    n = len(x_train_u8)
    step = max(1, n // max(1, max_batches * batch_size))
    indices = np.arange(0, n, step)
    for start in range(0, len(indices), batch_size):
        idx = indices[start : start + batch_size]
        bx = torch.from_numpy(x_train_u8[idx]).to(device=device, dtype=torch.float32)
        model(to_nchw(bx))
    for m in model.modules():
        if isinstance(m, nn.BatchNorm2d):
            m.momentum = 0.01
    model.eval()


@torch.no_grad()
def _evaluate_host(
    model: nn.Module,
    x_u8: np.ndarray,
    y_np: np.ndarray,
    batch_size: int,
    loss_fn: nn.Module,
    device: torch.device,
) -> tuple[float, float, float]:
    model.eval()
    preds_all = []
    total_loss = 0.0
    n = len(x_u8)
    for start in range(0, n, batch_size):
        end = min(start + batch_size, n)
        bx = torch.from_numpy(x_u8[start:end]).to(device=device, dtype=torch.float32)
        by = torch.from_numpy(y_np[start:end]).to(device=device)
        logits = model(to_nchw(bx))
        total_loss += float(loss_fn(logits, by)) * (end - start)
        preds_all.append(logits.argmax(dim=1).cpu().numpy())
    preds = np.concatenate(preds_all)
    acc = float((preds == y_np).mean())
    recalls = [float((preds[y_np == k] == k).mean()) for k in range(NB_CLASSES) if np.any(y_np == k)]
    return total_loss / n, acc, float(np.mean(recalls))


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
        default=600,
        help="Representative training images used for int8 PT2E calibration",
    )
    parser.add_argument("--warmup-epochs", type=int, default=5)
    parser.add_argument("--weight-decay", type=float, default=1e-4)
    parser.add_argument("--ema-decay", type=float, default=0.996)
    parser.set_defaults(
        optimizer="adamw",
        lr=2.5e-3,
        epochs=90,
        batch_size=128,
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

    log.info("Loading and firmware-resizing images to %s (uint8 host RAM) ...", INPUT_SHAPE)
    x_train_u8 = np.round(load_images(train_paths, INPUT_SHAPE, firmware_resize2)).clip(0, 255).astype(np.uint8)
    x_holdout_u8 = np.round(load_images(holdout_paths, INPUT_SHAPE, firmware_resize2)).clip(0, 255).astype(np.uint8)
    y_train = np.array([label_by_path[p] for p in train_paths], dtype=np.int64)
    y_holdout = np.array([label_by_path[p] for p in holdout_paths], dtype=np.int64)

    input_shape = (INPUT_SHAPE[2], INPUT_SHAPE[0], INPUT_SHAPE[1])  # C, H, W
    model = ARCHITECTURES[args.size](input_shape, NB_CLASSES).to(device)
    ema_model = copy.deepcopy(model).to(device)
    log.info("Model %s: %d parameters", args.size, count_parameters(model))

    loss_fn = nn.CrossEntropyLoss(label_smoothing=args.label_smoothing)
    eval_loss_fn = nn.CrossEntropyLoss()
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=args.weight_decay)

    def lr_lambda(ep: int) -> float:
        if ep < args.warmup_epochs:
            return float(ep + 1) / float(max(args.warmup_epochs, 1))
        progress = float(ep - args.warmup_epochs) / float(max(args.epochs - args.warmup_epochs, 1))
        return 0.02 + 0.98 * 0.5 * (1.0 + math.cos(math.pi * progress))

    scheduler = torch.optim.lr_scheduler.LambdaLR(optimizer, lr_lambda)

    h_in, w_in = INPUT_SHAPE[0], INPUT_SHAPE[1]
    ys = torch.linspace(-1.0, 1.0, h_in, device=device)
    xs = torch.linspace(-1.0, 1.0, w_in, device=device)
    grid_y, grid_x = torch.meshgrid(ys, xs, indexing="ij")

    args.output_dir.mkdir(parents=True, exist_ok=True)
    checkpoint_path = args.output_dir / f"{MODEL_TYPE}_{args.version:04d}_{args.size}_best.pt"

    rng_np = np.random.default_rng(args.seed)
    best_val_loss = float("inf")
    best_epoch = 0
    best_state: dict[str, torch.Tensor] | None = None
    stale = 0

    for epoch in range(1, args.epochs + 1):
        t0 = time.perf_counter()
        model.train()
        order = rng_np.permutation(len(x_train_u8))
        running_loss = 0.0
        n_seen = 0

        for start in range(0, len(order), args.batch_size):
            idx = order[start : start + args.batch_size]
            bx = torch.from_numpy(x_train_u8[idx]).to(device=device, dtype=torch.float32)
            by = torch.from_numpy(y_train[idx]).to(device=device)
            bx = _augment_batch_gpu(bx, gen, grid_y, grid_x)

            optimizer.zero_grad(set_to_none=True)
            logits = model(to_nchw(bx))
            loss = loss_fn(logits, by)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 2.0)
            optimizer.step()

            with torch.no_grad():
                d = args.ema_decay
                for ep_p, p in zip(ema_model.parameters(), model.parameters(), strict=True):
                    ep_p.mul_(d).add_(p, alpha=1.0 - d)
                for ep_b, b_buf in zip(ema_model.buffers(), model.buffers(), strict=True):
                    ep_b.copy_(b_buf)

            running_loss += float(loss.detach()) * len(idx)
            n_seen += len(idx)

        scheduler.step()
        val_loss, val_acc, val_bal = _evaluate_host(
            ema_model, x_holdout_u8, y_holdout, args.batch_size * 2, eval_loss_fn, device
        )
        dt = time.perf_counter() - t0
        cur_lr = optimizer.param_groups[0]["lr"]

        if val_loss < best_val_loss:
            best_val_loss = val_loss
            best_epoch = epoch
            best_state = {k: v.detach().cpu().clone() for k, v in ema_model.state_dict().items()}
            torch.save(best_state, checkpoint_path)
            stale = 0
        else:
            stale += 1

        if epoch == 1 or epoch % 5 == 0 or epoch == args.epochs or stale == 0:
            log.info(
                "epoch %d/%d: loss %.4f acc %.4f bal_acc %.4f val_loss %.4f lr %.2e %.2fs (%d img/s)",
                epoch,
                args.epochs,
                running_loss / max(n_seen, 1),
                val_acc,
                val_bal,
                val_loss,
                cur_lr,
                dt,
                int(n_seen / max(dt, 1e-6)),
            )
        if stale >= args.patience and epoch >= args.warmup_epochs + 20:
            log.info("Early stopping at epoch %d (best epoch %d)", epoch, best_epoch)
            break

    if best_state is not None:
        ema_model.load_state_dict({k: v.to(device) for k, v in best_state.items()})

    log.info("Recalibrating BatchNorm running stats on EMA weights ...")
    _recalibrate_bn(ema_model, x_train_u8, args.batch_size * 2, device)
    torch.save({k: v.detach().cpu() for k, v in ema_model.state_dict().items()}, checkpoint_path)

    val_loss, accuracy, bal_acc = _evaluate_host(
        ema_model, x_holdout_u8, y_holdout, args.batch_size * 2, eval_loss_fn, device
    )
    log.info(
        "Generated holdout (%d images): accuracy %.4f, balanced accuracy %.4f "
        "(best epoch %d, val_loss %.4f)",
        len(holdout_paths),
        accuracy,
        bal_acc,
        best_epoch,
        val_loss,
    )

    float_path = args.output_dir / build_filename(
        MODEL_TYPE, args.version, args.size, quantized=False
    )
    int8_path = args.output_dir / build_filename(
        MODEL_TYPE, args.version, args.size, quantized=True
    )
    # Representative calibration subset as float32 NHWC
    calib_idx = rng_np.choice(len(x_train_u8), size=min(args.calib_samples, len(x_train_u8)), replace=False)
    calib_f32 = x_train_u8[calib_idx].astype(np.float32)

    export_float(ema_model, input_shape, float_path)
    export_int8(ema_model, input_shape, calib_f32, int8_path, num_samples=len(calib_f32))

    verify_output_shape(float_path, NB_CLASSES)
    verify_output_shape(int8_path, NB_CLASSES)
    verify_firmware_ops(float_path)
    verify_firmware_ops(int8_path)
    log.info("Exported %s and %s", float_path, int8_path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
