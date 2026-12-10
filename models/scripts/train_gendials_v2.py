"""Round-two generated-only trainer for `cnn_s2` int8 dial-angle models.

Trains strictly on generated images (zero real crops in training, validation selection, or
int8 PT2E calibration). Uses `models/models/dials/architecture.py::cnn_s2` unmodified and
exports firmware-compatible float32 + int8 TFLite models (`[1,48,48,3]` -> `[1,2]` sin/cos).

Key training upgrades over round one (`train_gendials.py`, left untouched):
- Stores generated images as uint8 in host RAM (~345 MB for 50k crops) and transfers per
  minibatch to GPU as float32, keeping VRAM usage tiny and avoiding OOM.
- Stratified 5% internal validation across all 14 styles (best checkpoint selected strictly
  on generated internal validation; real hand-labelled crops are evaluation-only).
- Rich angle-exact GPU augmentation: isotropic zoom, shift, exact 360-deg label-coupled
  rotation, photometric/gamma jitter, online asymmetric clipped LED glare, patchy haze,
  vignetting, mild greyscale dropout, and sensor noise.
- Combined SmoothL1 + cosine angular loss keeps output vector norm crisp near 1.0 (avoiding
  int8 angular quantization drift on low-contrast fogged crops) while penalizing outliers.
- Exponential Moving Average (EMA) weights with BN recalibration on generated training data.

Usage:
    .venv/bin/python scripts/train_gendials_v2.py \
        --gen-dir ../datasets/dials/generated_v2 \
        --out-stem gendials3_s2 --epochs 75 --seed 42
"""

from __future__ import annotations

import argparse
import copy
import json
import logging
import math
import sys
import time
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F
from torch import nn

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common.data import list_labeled_paths, load_images, percent_label
from common.evaluate import evaluate_paths
from common.resize import firmware_resize2
from common.scale100 import FULL_SCALE, NB_OUTPUTS, encode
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
from models.dials.architecture import ARCHITECTURES

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("gendials_v2.train")

INPUT_SHAPE = (48, 48, 3)


def _style_of(path: Path) -> str:
    parts = path.stem.split("_")
    return "_".join(parts[1:-1]) if len(parts) >= 3 else "unknown"


def _decode(outputs: torch.Tensor) -> torch.Tensor:
    f1, f2 = outputs[:, 0], outputs[:, 1]
    return torch.remainder(torch.atan2(f1, f2) / (2 * torch.pi) + 2, 1) * FULL_SCALE


def _warp_nhwc(x: torch.Tensor, theta: torch.Tensor, padding_mode: str = "border") -> torch.Tensor:
    nchw = x.permute(0, 3, 1, 2).contiguous()
    grid = F.affine_grid(theta, list(nchw.shape), align_corners=True)
    warped = F.grid_sample(
        nchw, grid, align_corners=True, padding_mode=padding_mode, mode="bilinear"
    )
    return warped.permute(0, 2, 3, 1)


class _SpatialCoords:
    """Cached normalized [-1, 1] 48x48 spatial grid on target device."""

    def __init__(self, height: int, width: int, device: torch.device) -> None:
        ys = torch.linspace(-1.0, 1.0, height, device=device)
        xs = torch.linspace(-1.0, 1.0, width, device=device)
        yy, xx = torch.meshgrid(ys, xs, indexing="ij")
        self.xx = xx.view(1, height, width, 1)
        self.yy = yy.view(1, height, width, 1)


def augment_exact_v2(
    x: torch.Tensor,
    y: torch.Tensor,
    gen: torch.Generator,
    coords: _SpatialCoords,
    *,
    max_rot_deg: float = 180.0,
    zoom: float = 0.12,
    shift: float = 0.08,
    glare_prob: float = 0.28,
    haze_prob: float = 0.25,
    vig_prob: float = 0.20,
    gray_prob: float = 0.06,
) -> tuple[torch.Tensor, torch.Tensor]:
    """Angle-exact GPU augmentation with online glare, haze, vignetting, and noise."""
    batch = x.shape[0]
    dev = x.device
    dt = x.dtype

    # 1) Isotropic scale + shift + exact label-coupled rotation
    scale = 1.0 + (torch.rand(batch, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * zoom
    tx = (torch.rand(batch, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * shift
    ty = (torch.rand(batch, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * shift
    delta_deg = (
        torch.rand(batch, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0
    ) * max_rot_deg
    angle = delta_deg * (torch.pi / 180.0)
    cos_a = torch.cos(angle)
    sin_a = torch.sin(angle)

    inv_s = 1.0 / scale
    theta = torch.zeros((batch, 2, 3), device=dev, dtype=dt)
    theta[:, 0, 0] = cos_a * inv_s
    theta[:, 0, 1] = sin_a * inv_s
    theta[:, 0, 2] = tx
    theta[:, 1, 0] = -sin_a * inv_s
    theta[:, 1, 1] = cos_a * inv_s
    theta[:, 1, 2] = ty

    x = _warp_nhwc(x, theta, padding_mode="border")

    # Rotate sin/cos target clockwise by exact same delta
    s, c = y[:, 0], y[:, 1]
    y_rot = torch.stack([s * cos_a + c * sin_a, c * cos_a - s * sin_a], dim=1)

    shape = (batch, 1, 1, 1)

    # 2) Online asymmetric clipped specular glare hotspot
    if glare_prob > 0:
        do_g = (torch.rand(shape, device=dev, generator=gen, dtype=dt) < glare_prob).to(dt)
        gx = (torch.rand(shape, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * 0.85
        gy = (torch.rand(shape, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * 0.85
        sig = 0.22 + torch.rand(shape, device=dev, generator=gen, dtype=dt) * 0.42
        dist2 = (coords.xx - gx) ** 2 + (coords.yy - gy) ** 2
        spot = torch.exp(-dist2 / (2.0 * sig * sig))
        boost = (80.0 + torch.rand(shape, device=dev, generator=gen, dtype=dt) * 165.0) * do_g
        x = (x + spot * boost).clamp_(0.0, 255.0)

    # 3) Online veiling haze / fog wash (with slight spatial slope so it's patchy)
    if haze_prob > 0:
        do_h = (torch.rand(shape, device=dev, generator=gen, dtype=dt) < haze_prob).to(dt)
        hx = (torch.rand(shape, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * 0.45
        hy = (torch.rand(shape, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * 0.45
        slope = (0.75 + 0.35 * (coords.xx * hx + coords.yy * hy)).clamp(0.35, 1.1)
        haze_a = (
            (0.12 + torch.rand(shape, device=dev, generator=gen, dtype=dt) * 0.48) * slope * do_h
        ).clamp(0.0, 0.68)
        haze_val = 195.0 + torch.rand(shape, device=dev, generator=gen, dtype=dt) * 48.0
        x = x * (1.0 - haze_a) + haze_val * haze_a

    # 4) Online mild radial vignetting
    if vig_prob > 0:
        do_v = (torch.rand(shape, device=dev, generator=gen, dtype=dt) < vig_prob).to(dt)
        r2 = coords.xx**2 + coords.yy**2
        vig_s = (0.12 + torch.rand(shape, device=dev, generator=gen, dtype=dt) * 0.28) * do_v
        x = x * (1.0 - vig_s * r2 * 0.5).clamp(0.45, 1.0)

    # 5) Photometric contrast, brightness, and white-balance channel gain
    contrast = 1.0 + (torch.rand(shape, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * 0.20
    mean = x.mean(dim=(1, 2, 3), keepdim=True)
    x = mean + (x - mean) * contrast
    brightness = (torch.rand(shape, device=dev, generator=gen, dtype=dt) * 2.0 - 1.0) * 24.0
    x = x + brightness
    ch_gain = 1.0 + (
        torch.rand((batch, 1, 1, 3), device=dev, generator=gen, dtype=dt) * 2.0 - 1.0
    ) * 0.07
    x = x * ch_gain

    # 6) Occasional channel desaturation / monochrome dropout
    if gray_prob > 0:
        do_gr = (torch.rand(shape, device=dev, generator=gen, dtype=dt) < gray_prob).to(dt)
        luma = (
            0.299 * x[..., 0:1] + 0.587 * x[..., 1:2] + 0.114 * x[..., 2:3]
        ).expand_as(x)
        x = x * (1.0 - do_gr) + luma * do_gr

    # 7) Additive Gaussian sensor noise
    noise_std = torch.rand(shape, device=dev, generator=gen, dtype=dt) * 5.5
    noise = torch.randn(x.shape, device=dev, generator=gen, dtype=dt) * noise_std
    x = (x + noise).clamp_(0.0, 255.0)
    return x, y_rot


def _combined_loss(out: torch.Tensor, target: torch.Tensor, cos_weight: float = 0.35) -> torch.Tensor:
    """SmoothL1 on (sin, cos) plus cosine angular loss to keep output unit-norm & crisp."""
    l_huber = F.smooth_l1_loss(out, target, beta=0.15)
    if cos_weight <= 0.0:
        return l_huber
    out_norm = F.normalize(out, dim=1, eps=1e-6)
    cos_sim = (out_norm * target).sum(dim=1).clamp(-1.0, 1.0)
    l_ang = (1.0 - cos_sim).mean()
    return l_huber + cos_weight * l_ang


def _eval_u8_set(
    model: nn.Module,
    x_u8: np.ndarray,
    y_sc: np.ndarray,
    labels: np.ndarray,
    batch_size: int,
    device: torch.device,
    cos_weight: float,
) -> dict[str, float]:
    model.eval()
    preds = []
    total_loss = 0.0
    n = len(x_u8)
    with torch.no_grad():
        for start in range(0, n, batch_size):
            xb = torch.from_numpy(x_u8[start : start + batch_size]).to(device, dtype=torch.float32)
            yb = torch.from_numpy(y_sc[start : start + batch_size]).to(device)
            out = model(to_nchw(xb))
            preds.append(_decode(out).cpu().numpy())
            total_loss += float(_combined_loss(out, yb, cos_weight)) * len(xb)
    pred = np.concatenate(preds) if preds else np.zeros((0,), dtype=np.float32)
    errs = np.abs(pred - labels)
    errs = np.minimum(errs, FULL_SCALE - errs)
    return {
        "loss": total_loss / max(n, 1),
        "mae": float(errs.mean()) if n else 0.0,
        "within1": float((errs <= 1.0).mean()) if n else 0.0,
        "within2": float((errs <= 2.0).mean()) if n else 0.0,
        "worst": float(errs.max()) if n else 0.0,
        "p95": float(np.percentile(errs, 95)) if n else 0.0,
    }


def _recalibrate_bn(
    model: nn.Module,
    x_u8: np.ndarray,
    batch_size: int,
    device: torch.device,
    rng: np.random.Generator,
    max_samples: int = 8192,
) -> None:
    """Recompute BatchNorm running stats on clean training crops (important for EMA model)."""
    model.train()
    for m in model.modules():
        if isinstance(m, nn.BatchNorm2d):
            m.reset_running_stats()
            m.momentum = None  # exact cumulative moving average
    picks = rng.choice(len(x_u8), size=min(max_samples, len(x_u8)), replace=False)
    with torch.no_grad():
        for start in range(0, len(picks), batch_size):
            xb = torch.from_numpy(x_u8[picks[start : start + batch_size]]).to(
                device, dtype=torch.float32
            )
            model(to_nchw(xb))
    model.eval()


def equalize_conv_relu_bn(model: nn.Module) -> nn.Module:
    """Exact channel equalization for Conv2d(bias=False)->ReLU->BatchNorm2d before PT2E int8.

    Because bias=False and ReLU is positively homogeneous, dividing conv channel c by s_c > 0
    and rescaling BN's running_mean, running_var, and gamma preserves exact float32 outputs
    while preventing outlier channels from inflating per-tensor int8 activation scales.
    """
    m = copy.deepcopy(model).eval().cpu()
    seq = list(m.features.children())
    for i in range(len(seq) - 2):
        conv, act, bn = seq[i], seq[i + 1], seq[i + 2]
        if not (
            isinstance(conv, nn.Conv2d)
            and isinstance(act, nn.ReLU)
            and isinstance(bn, nn.BatchNorm2d)
        ):
            continue
        if conv.bias is not None:
            continue
        with torch.no_grad():
            std = torch.sqrt(bn.running_var + bn.eps)
            s = std.clamp(min=0.25)
            conv.weight.div_(s.view(-1, 1, 1, 1))
            bn.running_mean.div_(s)
            new_var = bn.running_var / (s * s)
            new_std = torch.sqrt(new_var + bn.eps)
            bn.weight.mul_(new_std / (std / s))
            bn.running_var.copy_(new_var)
    return m


def _stratified_split(
    paths: list[Path], val_frac: float, seed: int
) -> tuple[list[int], list[int]]:
    """Deterministic stratified train/val index split by style."""
    rng = np.random.default_rng(seed)
    by_style: dict[str, list[int]] = {}
    for idx, p in enumerate(paths):
        by_style.setdefault(_style_of(p), []).append(idx)
    train_idx: list[int] = []
    val_idx: list[int] = []
    for style in sorted(by_style):
        idxs = np.array(by_style[style], dtype=np.int64)
        rng.shuffle(idxs)
        n_val = max(25, round(len(idxs) * val_frac))
        val_idx.extend(idxs[:n_val].tolist())
        train_idx.extend(idxs[n_val:].tolist())
    return train_idx, val_idx


def _eval_tflite_full(mp: Path, paths: list[Path], labels: np.ndarray) -> dict:
    r = evaluate_paths(mp, paths, labels, scale=FULL_SCALE)
    errs = np.abs(r.predictions - r.labels)
    errs = np.minimum(errs, FULL_SCALE - errs)
    top_idx = np.argsort(-errs)[:5]
    worst_items = [
        {
            "file": paths[int(i)].name,
            "true": round(float(r.labels[int(i)]), 2),
            "pred": round(float(r.predictions[int(i)]), 2),
            "err": round(float(errs[int(i)]), 3),
        }
        for i in top_idx
    ]
    return {
        "n": r.n,
        "mae": round(r.mean_abs_error, 4),
        "within1": round(r.accuracy_within_0_1, 4),
        "within2": round(r.accuracy_within_0_2, 4),
        "worst": round(float(errs.max()), 4) if len(errs) else 0.0,
        "p95": round(float(np.percentile(errs, 95)), 4) if len(errs) else 0.0,
        "top5_errors": worst_items,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--size", choices=sorted(ARCHITECTURES), default="s2")
    parser.add_argument("--out-stem", type=str, default="gendials3_s2")
    parser.add_argument("--epochs", type=int, default=75)
    parser.add_argument("--warmup-epochs", type=int, default=5)
    parser.add_argument("--batch-size", type=int, default=64)
    parser.add_argument("--lr", type=float, default=1.2e-3)
    parser.add_argument("--weight-decay", type=float, default=2e-4)
    parser.add_argument("--cos-weight", type=float, default=0.0)
    parser.add_argument("--ema-decay", type=float, default=0.995)
    parser.add_argument("--zoom", type=float, default=0.10)
    parser.add_argument("--shift", type=float, default=0.10)
    parser.add_argument("--glare-prob", type=float, default=0.0)
    parser.add_argument("--haze-prob", type=float, default=0.22)
    parser.add_argument("--vig-prob", type=float, default=0.0)
    parser.add_argument("--gray-prob", type=float, default=0.0)
    parser.add_argument("--no-equalize", action="store_true")
    parser.add_argument("--recal-bn", action="store_true")
    parser.add_argument("--val-frac", type=float, default=0.05)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--vram-limit-gb", type=float, default=4.0)
    parser.add_argument("--gen-dir", type=Path, default=Path("../datasets/dials/generated_v2"))
    parser.add_argument("--cache-npz", type=Path, default=None, help="optional uint8 image cache")
    parser.add_argument("--raw-dir", type=Path, default=Path("models/dials/data/raw"))
    parser.add_argument("--output-dir", type=Path, default=Path("models/dials/output"))
    parser.add_argument(
        "--exclude-styles",
        type=str,
        default="",
        help="comma-separated style names to exclude (for style-ablation diagnostics)",
    )
    parser.add_argument("--no-export", action="store_true")
    parser.add_argument("--summary-json", type=Path, default=None)
    args = parser.parse_args()

    device = select_device()
    cap_vram(args.vram_limit_gb)
    seed_everything(args.seed)
    gen_gpu = generator(device, args.seed)
    rng_np = np.random.default_rng(args.seed)
    coords = _SpatialCoords(INPUT_SHAPE[0], INPUT_SHAPE[1], device)

    # 1) Load generated dataset ONLY for training + internal validation (NEVER real crops!)
    all_gen_paths, all_gen_labels = list_labeled_paths(args.gen_dir, percent_label)
    if not all_gen_paths:
        raise SystemExit(f"no generated images found under {args.gen_dir}")

    excluded = {s.strip() for s in args.exclude_styles.split(",") if s.strip()}
    if excluded:
        kept = [
            (p, y)
            for p, y in zip(all_gen_paths, all_gen_labels)
            if _style_of(p) not in excluded
        ]
        all_gen_paths = [p for p, _ in kept]
        all_gen_labels = np.array([y for _, y in kept], dtype=np.float32)
        log.info("Excluded styles %s -> %d generated images remain", sorted(excluded), len(all_gen_paths))

    tr_idx, val_idx = _stratified_split(all_gen_paths, args.val_frac, seed=99)
    gen_tr_paths = [all_gen_paths[i] for i in tr_idx]
    gen_val_paths = [all_gen_paths[i] for i in val_idx]
    l_gen_tr = np.array([all_gen_labels[i] for i in tr_idx], dtype=np.float32)
    l_gen_val = np.array([all_gen_labels[i] for i in val_idx], dtype=np.float32)
    y_gen_tr = encode(l_gen_tr)
    y_gen_val = encode(l_gen_val)

    log.info(
        "Loading generated images (train=%d, val=%d) via firmware_resize2...",
        len(gen_tr_paths),
        len(gen_val_paths),
    )
    t_load = time.perf_counter()
    if args.cache_npz and args.cache_npz.exists() and not excluded:
        cached = np.load(args.cache_npz)
        if len(cached["x_tr"]) == len(gen_tr_paths) and len(cached["x_val"]) == len(gen_val_paths):
            x_gen_tr_u8 = cached["x_tr"]
            x_gen_val_u8 = cached["x_val"]
            log.info("Loaded cached uint8 arrays from %s in %.2fs", args.cache_npz, time.perf_counter() - t_load)
        else:
            x_gen_tr_u8 = np.clip(np.rint(load_images(gen_tr_paths, INPUT_SHAPE, firmware_resize2)), 0, 255).astype(np.uint8)
            x_gen_val_u8 = np.clip(np.rint(load_images(gen_val_paths, INPUT_SHAPE, firmware_resize2)), 0, 255).astype(np.uint8)
    else:
        x_gen_tr_u8 = np.clip(
            np.rint(load_images(gen_tr_paths, INPUT_SHAPE, firmware_resize2)), 0, 255
        ).astype(np.uint8)
        x_gen_val_u8 = np.clip(
            np.rint(load_images(gen_val_paths, INPUT_SHAPE, firmware_resize2)), 0, 255
        ).astype(np.uint8)
        if args.cache_npz and not excluded:
            args.cache_npz.parent.mkdir(parents=True, exist_ok=True)
            np.savez(args.cache_npz, x_tr=x_gen_tr_u8, x_val=x_gen_val_u8)
            log.info("Saved uint8 cache to %s", args.cache_npz)
    log.info("Loaded %d crops as uint8 in %.1fs (%.1f MB RAM)",
             len(x_gen_tr_u8) + len(x_gen_val_u8),
             time.perf_counter() - t_load,
             (x_gen_tr_u8.nbytes + x_gen_val_u8.nbytes) / (1024 * 1024))

    # 2) Load real hand-labelled crops strictly for READ-ONLY evaluation if present
    all_raw_paths, all_raw_labels = (
        list_labeled_paths(args.raw_dir, percent_label) if args.raw_dir.is_dir() else ([], [])
    )
    has_real = len(all_raw_paths) > 0
    if has_real:
        label_by_raw = dict(zip(all_raw_paths, all_raw_labels))
        raw_tr_paths, raw_ho_paths = get_or_create_group_holdout(all_raw_paths, args.raw_dir)
        own_tr_paths = [p for p in raw_tr_paths if "eval" in p.parts]
        own_ho_paths = [p for p in raw_ho_paths if "eval" in p.parts]
        own_all_paths = sorted(own_tr_paths + own_ho_paths)

        l_own_ho = np.array([label_by_raw[p] for p in own_ho_paths], dtype=np.float32)
        l_own_all = np.array([label_by_raw[p] for p in own_all_paths], dtype=np.float32)
        y_own_ho = encode(l_own_ho)
        y_own_all = encode(l_own_all)
        x_own_ho_u8 = np.clip(
            np.rint(load_images(own_ho_paths, INPUT_SHAPE, firmware_resize2)), 0, 255
        ).astype(np.uint8)
        x_own_all_u8 = np.clip(
            np.rint(load_images(own_all_paths, INPUT_SHAPE, firmware_resize2)), 0, 255
        ).astype(np.uint8)
    else:
        own_ho_paths, own_all_paths = [], []
        l_own_ho = np.zeros(0, dtype=np.float32)
        l_own_all = np.zeros(0, dtype=np.float32)
        y_own_ho = np.zeros((0, 2), dtype=np.float32)
        y_own_all = np.zeros((0, 2), dtype=np.float32)
        x_own_ho_u8 = np.zeros((0, *INPUT_SHAPE), dtype=np.uint8)
        x_own_all_u8 = np.zeros((0, *INPUT_SHAPE), dtype=np.uint8)
        log.info("No real eval crops under %s; running generated-only validation", args.raw_dir)

    # 3) Build model (exact architecture from models/dials/architecture.py)
    torch_shape = (INPUT_SHAPE[2], INPUT_SHAPE[0], INPUT_SHAPE[1])
    model = ARCHITECTURES[args.size](torch_shape).to(device)
    ema_model = copy.deepcopy(model).to(device)
    for p in ema_model.parameters():
        p.requires_grad_(False)
    n_params = count_parameters(model)
    log.info("Model %s (%d params) on %s", args.size, n_params, device)

    optimizer = torch.optim.AdamW(
        model.parameters(), lr=args.lr, weight_decay=args.weight_decay
    )

    def lr_lambda(ep: int) -> float:
        if ep < args.warmup_epochs:
            return float(ep + 1) / float(max(args.warmup_epochs, 1))
        progress = float(ep - args.warmup_epochs) / float(max(args.epochs - args.warmup_epochs, 1))
        return 0.01 + 0.99 * 0.5 * (1.0 + math.cos(math.pi * progress))

    scheduler = torch.optim.lr_scheduler.LambdaLR(optimizer, lr_lambda)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    ckpt_path = args.output_dir / f"{args.out_stem}_best.pt"
    best_val_mae = float("inf")
    best_epoch = 0
    best_source = "raw"

    for epoch in range(1, args.epochs + 1):
        if device.type == "cuda":
            torch.cuda.synchronize()
        t0 = time.perf_counter()
        model.train()
        perm = rng_np.permutation(len(x_gen_tr_u8))
        running_loss = 0.0
        seen = 0

        for start in range(0, len(perm), args.batch_size):
            idx = perm[start : start + args.batch_size]
            xb = torch.from_numpy(x_gen_tr_u8[idx]).to(device, dtype=torch.float32)
            yb = torch.from_numpy(y_gen_tr[idx]).to(device)
            xb_aug, yb_aug = augment_exact_v2(
                xb,
                yb,
                gen_gpu,
                coords,
                zoom=args.zoom,
                shift=args.shift,
                glare_prob=args.glare_prob,
                haze_prob=args.haze_prob,
                vig_prob=args.vig_prob,
                gray_prob=args.gray_prob,
            )
            optimizer.zero_grad(set_to_none=True)
            out = model(to_nchw(xb_aug))
            loss = _combined_loss(out, yb_aug, args.cos_weight)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 2.0)
            optimizer.step()

            # Update EMA weights
            with torch.no_grad():
                d = args.ema_decay
                for p_ema, p_cur in zip(ema_model.parameters(), model.parameters()):
                    p_ema.mul_(d).add_(p_cur, alpha=1.0 - d)
                for b_ema, b_cur in zip(ema_model.buffers(), model.buffers()):
                    b_ema.copy_(b_cur)

            running_loss += float(loss.detach()) * len(idx)
            seen += len(idx)

        scheduler.step()

        # Checkpoint strictly on generated internal validation (never real holdout!)
        val_raw = _eval_u8_set(
            model, x_gen_val_u8, y_gen_val, l_gen_val, args.batch_size, device, args.cos_weight
        )
        val_ema = _eval_u8_set(
            ema_model, x_gen_val_u8, y_gen_val, l_gen_val, args.batch_size, device, args.cos_weight
        )
        cand_mae, cand_model, cand_src = (
            (val_ema["mae"], ema_model, "ema")
            if val_ema["mae"] <= val_raw["mae"]
            else (val_raw["mae"], model, "raw")
        )
        if cand_mae < best_val_mae:
            best_val_mae = cand_mae
            best_epoch = epoch
            best_source = cand_src
            torch.save(cand_model.state_dict(), ckpt_path)

        if epoch == 1 or epoch % 10 == 0 or epoch == args.epochs:
            dt_s = time.perf_counter() - t0
            if has_real:
                ho_m = _eval_u8_set(
                    cand_model, x_own_ho_u8, y_own_ho, l_own_ho, args.batch_size, device, args.cos_weight
                )
                log.info(
                    "ep %3d/%d | tr_loss %.4f | gen_val %.2f (raw %.2f ema %.2f, w %.1f) | "
                    "own_ho %.2f (<=1 %.1f%% <=2 %.1f%% w %.2f) | lr %.2e | %.1fs",
                    epoch,
                    args.epochs,
                    running_loss / max(seen, 1),
                    cand_mae,
                    val_raw["mae"],
                    val_ema["mae"],
                    val_ema["worst"] if cand_src == "ema" else val_raw["worst"],
                    ho_m["mae"],
                    ho_m["within1"] * 100,
                    ho_m["within2"] * 100,
                    ho_m["worst"],
                    optimizer.param_groups[0]["lr"],
                    dt_s,
                )
            else:
                log.info(
                    "ep %3d/%d | tr_loss %.4f | gen_val %.2f (raw %.2f ema %.2f, w %.1f) | lr %.2e | %.1fs",
                    epoch,
                    args.epochs,
                    running_loss / max(seen, 1),
                    cand_mae,
                    val_raw["mae"],
                    val_ema["mae"],
                    val_ema["worst"] if cand_src == "ema" else val_raw["worst"],
                    optimizer.param_groups[0]["lr"],
                    dt_s,
                )

    model.load_state_dict(torch.load(ckpt_path, weights_only=True))
    if best_source == "ema" and args.recal_bn:
        _recalibrate_bn(model, x_gen_tr_u8, args.batch_size, device, rng_np)
        torch.save(model.state_dict(), ckpt_path)
    log.info(
        "Restored best gen-val checkpoint from epoch %d (%s, gen_val_mae=%.3f)",
        best_epoch,
        best_source,
        best_val_mae,
    )

    m_gen_val_pt = _eval_u8_set(
        model, x_gen_val_u8, y_gen_val, l_gen_val, args.batch_size, device, args.cos_weight
    )
    if has_real:
        m_own_ho_pt = _eval_u8_set(
            model, x_own_ho_u8, y_own_ho, l_own_ho, args.batch_size, device, args.cos_weight
        )
        m_own_all_pt = _eval_u8_set(
            model, x_own_all_u8, y_own_all, l_own_all, args.batch_size, device, args.cos_weight
        )
        log.info(
            "PyTorch | gen-val(%d): MAE=%.3f worst=%.2f | own-ho(%d): MAE=%.3f <=1=%.1f%% <=2=%.1f%% worst=%.2f | "
            "own-all(%d): MAE=%.3f <=1=%.1f%% <=2=%.1f%% worst=%.2f",
            len(x_gen_val_u8),
            m_gen_val_pt["mae"],
            m_gen_val_pt["worst"],
            len(own_ho_paths),
            m_own_ho_pt["mae"],
            m_own_ho_pt["within1"] * 100,
            m_own_ho_pt["within2"] * 100,
            m_own_ho_pt["worst"],
            len(own_all_paths),
            m_own_all_pt["mae"],
            m_own_all_pt["within1"] * 100,
            m_own_all_pt["within2"] * 100,
            m_own_all_pt["worst"],
        )
    else:
        m_own_ho_pt = None
        m_own_all_pt = None
        log.info(
            "PyTorch | gen-val(%d): MAE=%.3f <=1=%.1f%% <=2=%.1f%% worst=%.2f",
            len(x_gen_val_u8),
            m_gen_val_pt["mae"],
            m_gen_val_pt["within1"] * 100,
            m_gen_val_pt["within2"] * 100,
            m_gen_val_pt["worst"],
        )

    summary = {
        "out_stem": args.out_stem,
        "size": args.size,
        "params": n_params,
        "seed": args.seed,
        "epochs": args.epochs,
        "best_epoch": best_epoch,
        "best_source": best_source,
        "best_gen_val_mae": round(best_val_mae, 4),
        "excluded_styles": sorted(excluded),
        "counts": {
            "gen_train": len(gen_tr_paths),
            "gen_val": len(gen_val_paths),
            "real_train": 0,
            "own_holdout": len(own_ho_paths),
            "own_all": len(own_all_paths),
        },
        "pytorch": {
            "gen_val": m_gen_val_pt,
            "own_holdout_35": m_own_ho_pt,
            "own_all_151": m_own_all_pt,
        },
    }

    if not args.no_export:
        # Balanced generated-only PT2E calibration set (zero real images!)
        cal_by_style: dict[str, list[int]] = {}
        for i, p in enumerate(gen_tr_paths):
            cal_by_style.setdefault(_style_of(p), []).append(i)
        cal_idx: list[int] = []
        per_s = max(16, 512 // max(len(cal_by_style), 1))
        for s in sorted(cal_by_style):
            arr = np.array(cal_by_style[s], dtype=np.int64)
            picks = rng_np.choice(arr, size=min(per_s, len(arr)), replace=False)
            cal_idx.extend(picks.tolist())
        cal_data = x_gen_tr_u8[cal_idx].astype(np.float32)

        float_path = args.output_dir / f"{args.out_stem}.tflite"
        int8_path = args.output_dir / f"{args.out_stem}_q.tflite"
        export_model = model if args.no_equalize else equalize_conv_relu_bn(model)
        export_float(export_model, torch_shape, float_path)
        export_int8(export_model, torch_shape, cal_data, int8_path, num_samples=len(cal_data))

        verify_output_shape(float_path, NB_OUTPUTS)
        verify_output_shape(int8_path, NB_OUTPUTS)
        verify_firmware_ops(float_path)
        verify_firmware_ops(int8_path)

        for key, mp in (("tflite_float", float_path), ("tflite_int8", int8_path)):
            entry: dict[str, object] = {
                "path": str(mp),
                "bytes": mp.stat().st_size,
                "gen_val": _eval_tflite_full(mp, gen_val_paths, l_gen_val),
            }
            if has_real:
                entry["own_holdout_35"] = _eval_tflite_full(mp, own_ho_paths, l_own_ho)
                entry["own_all_151"] = _eval_tflite_full(mp, own_all_paths, l_own_all)
            summary[key] = entry

        q = summary["tflite_int8"]
        if has_real:
            log.info(
                "INT8 TFLite (%s, %.1f KB) | own-ho(%d): MAE=%.2f (<=1=%.1f%%, <=2=%.1f%%, worst=%.2f) | "
                "own-all(%d): MAE=%.2f (<=1=%.1f%%, <=2=%.1f%%, worst=%.2f) | gen-val(%d): MAE=%.2f",
                int8_path.name,
                q["bytes"] / 1024,
                len(own_ho_paths),
                q["own_holdout_35"]["mae"],
                q["own_holdout_35"]["within1"] * 100,
                q["own_holdout_35"]["within2"] * 100,
                q["own_holdout_35"]["worst"],
                len(own_all_paths),
                q["own_all_151"]["mae"],
                q["own_all_151"]["within1"] * 100,
                q["own_all_151"]["within2"] * 100,
                q["own_all_151"]["worst"],
                len(gen_val_paths),
                q["gen_val"]["mae"],
            )
        else:
            log.info(
                "INT8 TFLite (%s, %.1f KB) | gen-val(%d): MAE=%.2f (<=1=%.1f%%, <=2=%.1f%%, worst=%.2f)",
                int8_path.name,
                q["bytes"] / 1024,
                len(gen_val_paths),
                q["gen_val"]["mae"],
                q["gen_val"]["within1"] * 100,
                q["gen_val"]["within2"] * 100,
                q["gen_val"]["worst"],
            )

    if args.summary_json:
        args.summary_json.parent.mkdir(parents=True, exist_ok=True)
        args.summary_json.write_text(json.dumps(summary, indent=2) + "\n")


if __name__ == "__main__":
    main()
