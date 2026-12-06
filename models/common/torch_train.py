"""Shared torch training pieces: device setup, GPU-side augmentation, epoch loop.

Images stay on the GPU as NHWC 0-255 float tensors, because that is the layout the
exported model takes and the augmentation is element-wise or a single grid_sample - it
costs nothing there, while doing it on the CPU would dominate an epoch for these models.
"""

from __future__ import annotations

import logging
import time
from collections.abc import Callable, Iterable
from pathlib import Path

import torch
import torch.nn.functional as F

log = logging.getLogger(__name__)


def select_device() -> torch.device:
    """Discrete GPU only: device 1 on this host is the iGPU, no use for training."""
    if not torch.cuda.is_available():
        raise SystemExit("no CUDA/ROCm device visible to torch - refusing to train on CPU")
    device = torch.device("cuda:0")
    properties = torch.cuda.get_device_properties(device)
    log.info(
        "Training on %s (%s, %.1f GiB, torch %s)",
        properties.name,
        getattr(properties, "gcnArchName", "n/a"),
        properties.total_memory / 1024**3,
        torch.__version__,
    )
    return device


def cap_vram(limit_gb: float) -> None:
    """Hard-cap this process's VRAM: the models are tiny, the rest stays usable."""
    if limit_gb <= 0:
        return
    properties = torch.cuda.get_device_properties(0)
    fraction = min(1.0, limit_gb * 1024**3 / properties.total_memory)
    torch.cuda.set_per_process_memory_fraction(fraction, 0)
    log.info("Capped GPU memory at %g GiB (%.1f%%)", limit_gb, fraction * 100)


def seed_everything(seed: int | None) -> None:
    if seed is None:
        return
    torch.manual_seed(seed)
    torch.cuda.manual_seed_all(seed)


def build_optimizer(name: str, params, lr: float | None) -> torch.optim.Optimizer:
    """Same names and default learning rates as the Keras path used."""
    defaults = {"rmsprop": 1e-3, "adam": 1e-3, "adadelta": 1.0}
    learning_rate = lr if lr is not None else defaults[name]
    if name == "rmsprop":
        return torch.optim.RMSprop(params, lr=learning_rate)
    if name == "adam":
        return torch.optim.Adam(params, lr=learning_rate)
    return torch.optim.Adadelta(params, lr=learning_rate, eps=1e-7)


def generator(device: torch.device, seed: int | None) -> torch.Generator:
    g = torch.Generator(device=device)
    g.manual_seed(0 if seed is None else seed)
    return g


def photometric(
    x: torch.Tensor, gen: torch.Generator, contrast: float = 0.1, brightness: float = 0.1
) -> torch.Tensor:
    """Per-image contrast and brightness jitter on 0-255 NHWC data.

    Colour and exposure are the only label-preserving changes for the digit crops: any
    geometric change can move ink across the crop edge and corrupt the N label.
    """
    batch = x.shape[0]
    shape = (batch, 1, 1, 1)
    factor = 1 + (torch.rand(shape, device=x.device, generator=gen) * 2 - 1) * contrast
    mean = x.mean(dim=(1, 2, 3), keepdim=True)
    x = (mean + (x - mean) * factor).clamp_(0, 255)
    shift = (torch.rand(shape, device=x.device, generator=gen) * 2 - 1) * brightness
    return (x + shift * 255).clamp_(0, 255)


def _warp(x: torch.Tensor, theta: torch.Tensor, padding_mode: str) -> torch.Tensor:
    """Affine sample of NHWC images; theta is (batch, 2, 3) in normalized coordinates."""
    nchw = x.permute(0, 3, 1, 2).contiguous()
    grid = F.affine_grid(theta, list(nchw.shape), align_corners=True)
    warped = F.grid_sample(
        nchw, grid, align_corners=True, padding_mode=padding_mode, mode="bilinear"
    )
    return warped.permute(0, 2, 3, 1)


def zoom_rotate(
    x: torch.Tensor, gen: torch.Generator, zoom: float = 0.1, rotation: float = 0.02
) -> torch.Tensor:
    """Zoom, rotation, contrast and brightness for the square dial crops.

    Square inputs only: with align_corners the normalized space is a uniform scale of the
    pixel space, so a pixel-space rotation is the same matrix in both.
    """
    side = x.shape[1]
    if side != x.shape[2]:
        raise ValueError(f"dial augmentation expects square crops, got {tuple(x.shape[1:3])}")
    batch = x.shape[0]
    zoom_x = 1 + (torch.rand(batch, device=x.device, generator=gen) * 2 - 1) * zoom
    zoom_y = 1 + (torch.rand(batch, device=x.device, generator=gen) * 2 - 1) * zoom
    angle = (torch.rand(batch, device=x.device, generator=gen) * 2 - 1) * rotation
    cos, sin = torch.cos(angle), torch.sin(angle)
    theta = torch.zeros((batch, 2, 3), device=x.device, dtype=x.dtype)
    theta[:, 0, 0] = cos / zoom_x
    theta[:, 0, 1] = sin / zoom_y
    theta[:, 1, 0] = -sin / zoom_x
    theta[:, 1, 1] = cos / zoom_y
    x = _warp(x, theta, padding_mode="reflection")
    return photometric(x, gen, contrast=0.1, brightness=0.1)


def rotate(
    x: torch.Tensor,
    label: torch.Tensor,
    delta_deg: torch.Tensor,
) -> tuple[torch.Tensor, torch.Tensor]:
    """Rotate square NHWC images and their sin/cos labels by delta_deg, clock convention.

    Positive delta turns the needle clockwise and adds delta/3.6 steps to the value, so
    the image can rotate without injecting label noise.
    """
    angle = delta_deg.to(x.device).to(x.dtype) * torch.pi / 180.0
    cos, sin = torch.cos(angle), torch.sin(angle)
    batch = x.shape[0]
    theta = torch.zeros((batch, 2, 3), device=x.device, dtype=x.dtype)
    # Rotating the content clockwise by delta samples the input at R(-delta) * p.
    theta[:, 0, 0] = cos
    theta[:, 0, 1] = sin
    theta[:, 1, 0] = -sin
    theta[:, 1, 1] = cos
    rotated = _warp(x, theta, padding_mode="zeros")
    s, c = label[:, 0], label[:, 1]
    new_label = torch.stack([s * cos + c * sin, c * cos - s * sin], dim=1)
    return rotated, new_label


def rotate_with_label(
    x: torch.Tensor,
    label: torch.Tensor,
    gen: torch.Generator,
    max_deg: float = 7.2,
) -> tuple[torch.Tensor, torch.Tensor]:
    """rotate() with one random angle per image, uniform in +-max_deg."""
    batch = x.shape[0]
    delta = (torch.rand(batch, device=x.device, generator=gen) * 2 - 1) * max_deg
    return rotate(x, label, delta)


def to_nchw(features: torch.Tensor) -> torch.Tensor:
    """NHWC -> NCHW; the copy matters: MIOpen convolutions on the permuted view run ~10x slower."""
    return features.permute(0, 3, 1, 2).contiguous()


def count_parameters(model: torch.nn.Module) -> int:
    return sum(p.numel() for p in model.parameters())


def keras_style_init(model: torch.nn.Module) -> torch.nn.Module:
    """Keras defaults: glorot_uniform kernels and zero biases.

    torch's own defaults are kaiming_uniform kernels and uniform biases, so without this
    the two trainers never start from the same distribution.
    """
    for layer in model.modules():
        if isinstance(layer, (torch.nn.Conv2d, torch.nn.Linear)):
            torch.nn.init.xavier_uniform_(layer.weight)
            if layer.bias is not None:
                torch.nn.init.zeros_(layer.bias)
    return model


def _sync() -> None:
    if torch.cuda.is_available():
        torch.cuda.synchronize()


def fit(
    model: torch.nn.Module,
    loss_fn: Callable[[torch.Tensor, torch.Tensor], torch.Tensor],
    epoch_batches: Callable[[], Iterable[tuple[torch.Tensor, torch.Tensor]]],
    evaluate: Callable[[], tuple[float, dict[str, float]]],
    optimizer: torch.optim.Optimizer,
    scheduler,
    *,
    epochs: int,
    patience: int,
    checkpoint_path: Path,
    log: logging.Logger,
) -> dict[str, float]:
    """Train until val_loss stops improving, then restore the best epoch's weights."""
    best_loss = float("inf")
    best_epoch = 0
    stale = 0
    finished = 0
    for epoch in range(1, epochs + 1):
        _sync()
        start = time.perf_counter()

        model.train()
        running = 0.0
        seen = 0
        for features, targets in epoch_batches():
            optimizer.zero_grad(set_to_none=True)
            loss = loss_fn(model(features), targets)
            loss.backward()
            optimizer.step()
            running += float(loss.detach()) * len(features)
            seen += len(features)
        train_loss = running / max(seen, 1)

        val_loss, metrics = evaluate()
        scheduler.step(val_loss)

        elapsed = time.perf_counter() - start
        averaged = " ".join(f"{name} {value:.4f}" for name, value in metrics.items())
        log.info(
            "epoch %d/%d: loss %.4f %s val_loss %.4f lr %.4g %.2fs (%.0f img/s)",
            epoch,
            epochs,
            train_loss,
            averaged,
            val_loss,
            optimizer.param_groups[0]["lr"],
            elapsed,
            seen / elapsed,
        )

        finished = epoch
        if val_loss < best_loss:
            best_loss, best_epoch, stale = val_loss, epoch, 0
            checkpoint_path.parent.mkdir(parents=True, exist_ok=True)
            torch.save(model.state_dict(), checkpoint_path)
        else:
            stale += 1
            if stale >= patience:
                log.info(
                    "no improvement for %d epochs, stopping (best epoch %d, val_loss %.4f)",
                    patience,
                    best_epoch,
                    best_loss,
                )
                break

    model.load_state_dict(torch.load(checkpoint_path, weights_only=True))
    return {"epochs": finished, "best_epoch": best_epoch, "best_val_loss": best_loss}
