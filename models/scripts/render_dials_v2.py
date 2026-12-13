"""Round-two procedural analog dial generator with broad style and disturbance coverage.

Extends round-one's `render_dials.py` (left untouched) with 14 diverse dial families,
explicit multi-dial water-meter cluster framing, 7 needle geometries (including
counterweight and bent-tip), 4 pivot types (slotted/Phillips screws, rivets, plain hubs),
expanded face materials, scales, colour schemes, and realistic optical disturbances
(asymmetric clipped LED glare, heavy condensation fog with micro-droplets, motion smear,
low-light/IR night-mode greyscale, exposure clipping, vignetting, JPEG/sensor noise).

Exact angle contract:
- Filename: `{step:02d}pct_{style}_{idx:06d}.jpg` (0-99 steps, 3.6 deg/step, 0 = up, CW+).
- Pre-warp angle is solved through the exact forward camera homography H so the post-warp
  pivot-to-tip ray matches `step * 3.6 deg` to `< 0.01 deg`.

Usage:
    .venv/bin/python scripts/render_dials_v2.py \
        --out-dir ../datasets/dials/generated \
        --count 120000 --seed 2026 --workers 8 --contact-sheet
"""

from __future__ import annotations

import argparse
import io
import json
import logging
import math
import os
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("render_dials_v2")

CANVAS_SIZE = 256
STEPS_PER_REV = 100
DEG_PER_STEP = 360.0 / STEPS_PER_REV

# 21 diverse dial families with relative weights summing to 1.20. At 120,000 images every
# style has an exact multiple of 100 images (30 to 200 per step), ensuring 100/100 angle
# coverage per style.
STYLE_WEIGHTS: tuple[tuple[str, float], ...] = (
    ("meter_cluster_teardrop", 0.16),
    ("utility_plastic_mixed", 0.08),
    ("enamel_classic", 0.06),
    ("white_on_black", 0.06),
    ("painted_metal", 0.05),
    ("black_on_white", 0.05),
    ("rust_corroded", 0.05),
    ("yellowed_dirty", 0.05),
    ("blue_needle", 0.05),
    ("water_spotted", 0.05),
    ("brushed_metal", 0.04),
    ("ticks_only_minimal", 0.04),
    ("cropped_occluded", 0.04),
    ("ir_night_greyscale", 0.04),
    ("brass_vintage", 0.03),
    ("green_needle", 0.03),
    ("orange_high_vis", 0.03),
    ("dual_ring_gauge", 0.03),
    ("low_contrast_fogged", 0.03),
    ("glossy_glare_plastic", 0.03),
    ("pressure_gauge", 0.20),
)

_FONT_CANDIDATES: dict[str, tuple[str, ...]] = {
    "condensed": (
        "/usr/share/fonts/gsfonts/NimbusSansNarrow-Regular.otf",
        "/usr/share/fonts/gsfonts/NimbusSansNarrow-Bold.otf",
        "/usr/share/fonts/TTF/DejaVuSansCondensed.ttf",
        "/usr/share/fonts/TTF/DejaVuSansCondensed-Bold.ttf",
        "/usr/share/fonts/TTF/FiraSansCompressed-Bold.ttf",
    ),
    "sans": (
        "/usr/share/fonts/adobe-source-sans/SourceSans3-Regular.otf",
        "/usr/share/fonts/adobe-source-sans/SourceSans3-Semibold.otf",
        "/usr/share/fonts/adobe-source-sans/SourceSans3-Bold.otf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/gsfonts/NimbusSans-Regular.otf",
        "/usr/share/fonts/gsfonts/NimbusSans-Bold.otf",
        "/usr/share/fonts/gsfonts/URWGothic-Demi.otf",
        "/usr/share/fonts/TTF/FiraSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    ),
    "serif": (
        "/usr/share/fonts/liberation/LiberationSerif-Bold.ttf",
        "/usr/share/fonts/liberation/LiberationSerif-Regular.ttf",
        "/usr/share/fonts/gsfonts/NimbusRoman-Bold.otf",
        "/usr/share/fonts/gsfonts/NimbusRoman-Regular.otf",
        "/usr/share/fonts/TTF/DejaVuSerif-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSerifCondensed-Bold.ttf",
    ),
    "mono": (
        "/usr/share/fonts/liberation/LiberationMono-Bold.ttf",
        "/usr/share/fonts/gsfonts/NimbusMonoPS-Bold.otf",
        "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf",
    ),
}

_FONT_CACHE: dict[tuple[str, int], ImageFont.FreeTypeFont | ImageFont.ImageFont] = {}
_AVAILABLE_FONTS: dict[str, list[str]] | None = None


def _discover_fonts() -> dict[str, list[str]]:
    global _AVAILABLE_FONTS
    if _AVAILABLE_FONTS is not None:
        return _AVAILABLE_FONTS
    found: dict[str, list[str]] = {}
    for family, paths in _FONT_CANDIDATES.items():
        found[family] = [p for p in paths if os.path.isfile(p)]
    all_found = [p for ps in found.values() for p in ps]
    for family, paths in found.items():
        if not paths:
            found[family] = all_found
    _AVAILABLE_FONTS = found
    return found


def _get_font(
    family: str, size: int, rng: np.random.Generator
) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    fonts = _discover_fonts().get(family, [])
    if not fonts:
        return ImageFont.load_default()
    path = fonts[int(rng.integers(0, len(fonts)))]
    key = (path, max(8, size))
    if key not in _FONT_CACHE:
        _FONT_CACHE[key] = ImageFont.truetype(path, max(8, size))
    return _FONT_CACHE[key]


def _clock_unit(deg: float) -> tuple[float, float]:
    """Unit vector for clockwise-from-top angle in screen coordinates (x right, y down)."""
    rad = math.radians(deg)
    return math.sin(rad), -math.cos(rad)


def _apply_homography_pt(H: np.ndarray, x: float, y: float) -> tuple[float, float]:
    v = H @ np.array([x, y, 1.0], dtype=np.float64)
    return float(v[0] / v[2]), float(v[1] / v[2])


def _angle_diff_deg(a: float, b: float) -> float:
    return ((a - b + 180.0) % 360.0) - 180.0


def build_camera_homography(
    size: int,
    rot_deg: float,
    persp_strength: float,
    rng: np.random.Generator,
    tilt_bias: tuple[float, float] = (0.0, 0.0),
) -> np.ndarray:
    """Build a 3x3 homography combining rotation, random perspective, and optional off-axis tilt."""
    c = size * 0.5
    rad = math.radians(rot_deg)
    cos_a, sin_a = math.cos(rad), math.sin(rad)
    R = np.array(
        [
            [cos_a, -sin_a, c - c * cos_a + c * sin_a],
            [sin_a, cos_a, c - c * sin_a - c * cos_a],
            [0.0, 0.0, 1.0],
        ],
        dtype=np.float64,
    )
    bx, by = tilt_bias
    if persp_strength <= 1e-6 and abs(bx) <= 1e-6 and abs(by) <= 1e-6:
        return R

    src = np.array([[0, 0], [size, 0], [size, size], [0, size]], dtype=np.float32)
    jitter = rng.uniform(-persp_strength, persp_strength, size=(4, 2)).astype(np.float32) * size
    # Add coherent keystone tilt simulating viewing one of 4 dials off-axis
    keystone = np.array(
        [
            [-bx * size, -by * size],
            [bx * size, -by * size],
            [bx * size * 0.6, by * size],
            [-bx * size * 0.6, by * size],
        ],
        dtype=np.float32,
    )
    dst = src + jitter + keystone
    P = cv2.getPerspectiveTransform(src, dst)
    return P @ R


def solve_prewarp_angle(
    H: np.ndarray,
    pivot: tuple[float, float],
    tip_radius: float,
    target_deg: float,
) -> float:
    """Solve for pre-warp needle angle so post-warp ray H(pivot)->H(tip) equals target_deg."""
    px, py = pivot
    p0x, p0y = _apply_homography_pt(H, px, py)
    theta = target_deg
    for _ in range(10):
        ux, uy = _clock_unit(theta)
        p1x, p1y = _apply_homography_pt(H, px + tip_radius * ux, py + tip_radius * uy)
        actual = math.degrees(math.atan2(p1x - p0x, -(p1y - p0y))) % 360.0
        err = _angle_diff_deg(target_deg, actual)
        if abs(err) < 1e-4:
            break
        theta = (theta + err) % 360.0
    return theta


def _alpha_composite(dst_rgb: np.ndarray, src_rgba: np.ndarray) -> np.ndarray:
    alpha = src_rgba[..., 3:4].astype(np.float32) / 255.0
    rgb = src_rgba[..., :3].astype(np.float32)
    return dst_rgb * (1.0 - alpha) + rgb * alpha


def _make_grid(size: int) -> tuple[np.ndarray, np.ndarray]:
    coords = np.arange(size, dtype=np.float32)
    return np.meshgrid(coords, coords)


_XX, _YY = _make_grid(CANVAS_SIZE)


def _draw_adjacent_cluster_dials(
    canvas: np.ndarray,
    cx: float,
    cy: float,
    radius: float,
    dark_face: bool,
    rng: np.random.Generator,
) -> np.ndarray:
    """Render partial neighboring dials from a 4-dial meter cluster around the target dial."""
    S = CANVAS_SIZE
    overlay = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)

    # 4-dial meters typically place sub-dials in an arc or 2x2 / 1x4 row; pick 1-3 neighbors
    base_ang = rng.uniform(0, 2 * math.pi)
    n_neighbors = int(rng.integers(1, 4))
    step_ang = rng.choice([math.radians(52), math.radians(65), math.radians(90), math.radians(120)])
    ring_col = (200, 205, 210, 215) if dark_face else (38, 42, 46, 225)
    tick_col = (190, 195, 200, 195) if dark_face else (32, 36, 40, 205)
    ptr_col = (210, 52, 42, 220) if not dark_face else (230, 100, 45, 220)

    for k in range(n_neighbors):
        ang = base_ang + (k - (n_neighbors - 1) * 0.5) * step_ang + rng.uniform(-0.18, 0.18)
        spacing = radius * rng.uniform(2.02, 2.38)
        ncx = cx + math.cos(ang) * spacing
        ncy = cy + math.sin(ang) * spacing
        nr = radius * rng.uniform(0.92, 1.06)
        # Skip if completely outside canvas
        if ncx + nr < -6 or ncx - nr > S + 6 or ncy + nr < -6 or ncy - nr > S + 6:
            continue
        draw.ellipse(
            [ncx - nr, ncy - nr, ncx + nr, ncy + nr],
            outline=ring_col,
            width=max(2, int(S * 0.015)),
        )
        # Draw a few ticks and partial numerals on the peeking neighbor dial
        font = _get_font("condensed", max(14, int(nr * 0.28)), rng)
        for ti in range(10):
            t_deg = ti * 36.0
            ux, uy = _clock_unit(t_deg)
            p1 = (ncx + nr * 0.85 * ux, ncy + nr * 0.85 * uy)
            p2 = (ncx + nr * 0.97 * ux, ncy + nr * 0.97 * uy)
            draw.line([p1, p2], fill=tick_col, width=max(2, int(nr * 0.028)))
            tx = ncx + nr * 0.68 * ux
            ty = ncy + nr * 0.68 * uy
            if -20 < tx < S + 20 and -20 < ty < S + 20:
                draw.text((tx - 7, ty - 10), str(ti), fill=tick_col, font=font)
        # Neighbor pointer tip might barely peek if spacing is tight (kept subtle to avoid stealing focus)
        if spacing > radius * 2.18 and rng.random() < 0.45:
            n_ang = rng.uniform(0, 360)
            nux, nuy = _clock_unit(n_ang)
            draw.line(
                [(ncx, ncy), (ncx + nr * 0.80 * nux, ncy + nr * 0.80 * nuy)],
                fill=(*ptr_col[:3], 150),
                width=max(2, int(nr * 0.07)),
            )

    # Meter-plate labels ("x 0.1", "x 0.01", "x 0.001", "x 0.0001", "m³") in corners
    if rng.random() < 0.70:
        font_lbl = _get_font("condensed", int(rng.uniform(15, 23)), rng)
        txt = str(rng.choice(["x 0.1", "x 0.01", "x 0.001", "x 0.0001", "m³", "L", "R80H"]))
        col_txt = (210, 55, 45, 200) if (not dark_face and rng.random() < 0.45) else ring_col
        tx = float(rng.choice([rng.uniform(3, 24), rng.uniform(S - 64, S - 22)]))
        ty = float(rng.choice([rng.uniform(3, 20), rng.uniform(S - 28, S - 10)]))
        draw.text((tx, ty), txt, fill=col_txt, font=font_lbl)

    # Optional mounting screw / housing seam or dark corner frame lip
    if rng.random() < 0.45:
        c_idx = int(rng.integers(0, 4))
        sz_a = int(rng.uniform(30, 88))
        sz_b = int(rng.uniform(30, 88))
        pts = [
            [(0, 0), (sz_a, 0), (0, sz_b)],
            [(S, 0), (S - sz_a, 0), (S, sz_b)],
            [(0, S), (sz_a, S), (0, S - sz_b)],
            [(S, S), (S - sz_a, S), (S, S - sz_b)],
        ][c_idx]
        draw.polygon(pts, fill=(24, 28, 32, int(rng.uniform(140, 235))))

    return _alpha_composite(canvas, np.array(overlay))


def _draw_background_and_face(
    style: str,
    effective_style: str,
    cx: float,
    cy: float,
    radius: float,
    rng: np.random.Generator,
) -> tuple[np.ndarray, dict]:
    """Render outer plate, neighbor dials, face material texture, bezel, and recessed rings."""
    S = CANVAS_SIZE
    dx = _XX - cx
    dy = _YY - cy
    dist = np.sqrt(dx * dx + dy * dy)
    angle_map = np.arctan2(dy, dx)

    dark_face = effective_style == "white_on_black" or (
        effective_style in ("ticks_only_minimal", "cropped_occluded", "water_spotted", "orange_high_vis")
        and rng.random() < 0.30
    ) or (effective_style == "pressure_gauge" and rng.random() < 0.12)

    # Choose base face material
    if effective_style in ("meter_cluster_teardrop", "utility_plastic_mixed", "glossy_glare_plastic"):
        material = "printed_plastic"
    elif effective_style in ("enamel_classic", "dual_ring_gauge"):
        material = "enamel"
    elif effective_style == "painted_metal":
        material = "painted_metal"
    elif effective_style in ("brushed_metal", "brass_vintage"):
        material = "brushed_metal"
    elif effective_style == "rust_corroded":
        material = "rust"
    elif effective_style in ("yellowed_dirty", "low_contrast_fogged"):
        material = "yellowed"
    elif effective_style == "white_on_black":
        material = str(rng.choice(["painted_metal", "printed_plastic", "enamel"]))
    elif effective_style == "black_on_white":
        material = str(rng.choice(["enamel", "printed_plastic", "painted_metal"]))
    elif effective_style in ("blue_needle", "green_needle"):
        material = str(rng.choice(["enamel", "printed_plastic", "brushed_metal", "painted_metal"]))
    else:
        material = str(
            rng.choice(["printed_plastic", "enamel", "painted_metal", "yellowed", "brushed_metal"])
        )

    # --- Base faceplate color ---
    if dark_face:
        base_d = rng.uniform(16, 54)
        plate_col = np.clip(base_d + rng.uniform(-6, 8, size=3).astype(np.float32), 10, 68)
    elif effective_style == "brass_vintage":
        plate_col = np.array(
            [rng.uniform(195, 228), rng.uniform(168, 204), rng.uniform(98, 138)], dtype=np.float32
        )
    elif material == "brushed_metal":
        base_m = rng.uniform(150, 215)
        tint = np.array([14, 6, -18], dtype=np.float32) if rng.random() < 0.25 else rng.uniform(-10, 10, size=3).astype(np.float32)
        plate_col = np.clip(base_m + tint, 90, 238)
    elif material == "yellowed":
        plate_col = np.array(
            [rng.uniform(195, 232), rng.uniform(180, 218), rng.uniform(132, 178)], dtype=np.float32
        )
    elif material == "rust":
        plate_col = np.array(
            [rng.uniform(175, 218), rng.uniform(158, 198), rng.uniform(130, 172)], dtype=np.float32
        )
    elif material == "enamel":
        plate_col = np.array(
            [rng.uniform(224, 250), rng.uniform(220, 246), rng.uniform(204, 236)], dtype=np.float32
        )
    elif material == "painted_metal":
        pal = [
            (rng.uniform(205, 240), rng.uniform(208, 240), rng.uniform(205, 238)),  # white/grey
            (rng.uniform(185, 215), rng.uniform(195, 220), rng.uniform(182, 208)),  # pale industrial sage
            (rng.uniform(215, 240), rng.uniform(210, 232), rng.uniform(190, 212)),  # warm cream
        ]
        plate_col = np.array(pal[int(rng.integers(0, len(pal)))], dtype=np.float32)
    else:  # printed_plastic
        base_w = rng.uniform(208, 248)
        plate_col = np.clip(base_w + rng.uniform(-8, 8, size=3).astype(np.float32), 188, 252)

    canvas = np.empty((S, S, 3), dtype=np.float32)
    canvas[:] = plate_col

    # Multi-dial cluster context (always on meter_cluster_teardrop, sometimes on utility/water/cropped)
    if effective_style == "meter_cluster_teardrop" or (
        effective_style in ("utility_plastic_mixed", "water_spotted", "cropped_occluded")
        and rng.random() < 0.50
    ):
        canvas = _draw_adjacent_cluster_dials(canvas, cx, cy, radius, dark_face, rng)

    # --- Dial face material inside circle ---
    face = np.empty((S, S, 3), dtype=np.float32)
    if dark_face:
        face_col = np.clip(
            np.array([rng.uniform(18, 54), rng.uniform(18, 54), rng.uniform(20, 58)], dtype=np.float32),
            12,
            66,
        )
        face[:] = face_col
    else:
        face[:] = np.clip(plate_col + rng.uniform(-8, 10, size=3).astype(np.float32), 60, 253)

    if material == "brushed_metal" and not dark_face:
        phase = rng.uniform(0, math.pi)
        sunburst = np.cos(2.0 * angle_map + phase) * rng.uniform(14, 34)
        fine_ring = np.sin(dist * rng.uniform(0.9, 1.9)) * rng.uniform(2.5, 6.5)
        face = np.clip(face + (sunburst + fine_ring)[..., None], 0, 255)
    elif material == "painted_metal":
        # Subtle micro-grain orange-peel paint texture
        grain = rng.normal(0, rng.uniform(2.0, 5.5), (S // 2, S // 2)).astype(np.float32)
        grain = cv2.resize(grain, (S, S), interpolation=cv2.INTER_LINEAR)
        face = np.clip(face + grain[..., None], 0, 255)
        # Occasional tiny paint chip near rim
        if rng.random() < 0.35:
            chip_a = rng.uniform(0, 2 * math.pi)
            chip_x = cx + math.cos(chip_a) * radius * rng.uniform(0.75, 0.94)
            chip_y = cy + math.sin(chip_a) * radius * rng.uniform(0.75, 0.94)
            chip_r = rng.uniform(5, 14)
            chip_m = np.exp(-(((_XX - chip_x) ** 2 + (_YY - chip_y) ** 2) / (2 * chip_r * chip_r)))
            metal_col = np.array([128, 130, 134], dtype=np.float32)
            a = np.clip((chip_m - 0.35) * 2.5, 0.0, 0.85)[..., None]
            face = face * (1.0 - a) + metal_col * a
    elif material == "enamel":
        # Glossy porcelain slight center glow & subtle warm edge falloff
        r_norm = np.clip(dist / max(radius, 1.0), 0.0, 1.4)
        enamel_sheen = np.exp(-((r_norm * 1.1) ** 2)) * rng.uniform(4, 14)
        face = np.clip(face + enamel_sheen[..., None], 0, 255)
    elif material == "yellowed":
        noise_lo = rng.normal(0, 1, (14, 14)).astype(np.float32)
        stain = cv2.resize(noise_lo, (S, S), interpolation=cv2.INTER_CUBIC)
        face[..., 0] = np.clip(face[..., 0] + stain * 6 - 2, 0, 255)
        face[..., 1] = np.clip(face[..., 1] + stain * 8 - 5, 0, 255)
        face[..., 2] = np.clip(face[..., 2] + stain * 11 - 12, 0, 255)
        rim_grime = np.clip((dist / max(radius, 1.0) - 0.66) / 0.34, 0.0, 1.0) ** 1.7
        face = face * (1.0 - rim_grime[..., None] * rng.uniform(0.18, 0.42))
    elif material == "rust":
        # Organic rust: fine ferric pitting + rim-creeping corrosion wash (not hard camo blobs)
        noise_lo = cv2.resize(
            rng.uniform(0.0, 1.0, (10, 10)).astype(np.float32), (S, S), interpolation=cv2.INTER_CUBIC
        )
        noise_mid = cv2.resize(
            rng.uniform(0.0, 1.0, (28, 28)).astype(np.float32), (S, S), interpolation=cv2.INTER_LINEAR
        )
        noise_hi = cv2.resize(
            rng.uniform(0.0, 1.0, (72, 72)).astype(np.float32), (S, S), interpolation=cv2.INTER_LINEAR
        )
        rim_creep = np.clip((dist / max(radius, 1.0) - 0.45) / 0.55, 0.0, 1.0) ** 1.4
        hub_creep = np.exp(-((dist / max(radius * 0.32, 1.0)) ** 2)) * 0.45
        rust_field = (noise_lo * 0.45 + noise_mid * 0.30 + noise_hi * 0.25) * (
            0.35 + 0.85 * np.maximum(rim_creep, hub_creep)
        )
        rust_mask = np.clip((rust_field - 0.38) * 1.15, 0.0, 0.56)[..., None]
        rust_col = np.array(
            [rng.uniform(122, 165), rng.uniform(62, 92), rng.uniform(32, 54)], dtype=np.float32
        )
        face = face * (1.0 - rust_mask) + rust_col * rust_mask
        # Subtle warm oxide patina across whole face
        face[..., 2] = np.clip(face[..., 2] - rng.uniform(8, 20), 0, 255)

    # Radial dome gradient + directional lighting gradient
    r_norm = np.clip(dist / max(radius, 1.0), 0.0, 1.5)
    grad_strength = rng.uniform(-14, 16) if dark_face else rng.uniform(-24, 10)
    face = np.clip(face + grad_strength * (r_norm**2)[..., None], 0, 255)

    light_ang = float(rng.uniform(0, 2 * math.pi))
    dir_grad = (
        (dx * math.cos(light_ang) + dy * math.sin(light_ang)) / max(radius, 1.0)
    ) * rng.uniform(4.0, 20.0)
    face = np.clip(face + dir_grad[..., None], 0, 255)

    inside_alpha = np.clip((radius - dist) * 1.2 + 0.5, 0.0, 1.0)[..., None]
    canvas = canvas * (1.0 - inside_alpha) + face * inside_alpha

    # --- Bezel / outer ring & inner bevel shadow ---
    ring_w = (
        rng.uniform(2.2, 5.2)
        if effective_style in ("meter_cluster_teardrop", "utility_plastic_mixed")
        else rng.uniform(2.4, 9.0)
    )
    ring_band = np.clip(1.0 - np.abs(dist - radius) / (ring_w * 0.6), 0.0, 1.0)[..., None]
    if dark_face:
        ring_col = np.array([rng.uniform(110, 215)] * 3, dtype=np.float32)
    elif material == "rust":
        ring_col = np.array([rng.uniform(72, 118), rng.uniform(40, 65), rng.uniform(26, 44)], dtype=np.float32)
    else:
        ring_col = np.array(
            [rng.uniform(20, 76), rng.uniform(22, 78), rng.uniform(24, 82)], dtype=np.float32
        )
    canvas = canvas * (1.0 - ring_band * 0.92) + ring_col * (ring_band * 0.92)

    inner_bevel = np.exp(-(((dist - (radius - ring_w * 0.8)) / (ring_w * 1.3)) ** 2))
    canvas = np.clip(canvas - inner_bevel[..., None] * rng.uniform(8, 30), 0, 255)

    # Recessed circular hub groove (distinctive on water-meter plastic faces)
    if effective_style in ("meter_cluster_teardrop", "utility_plastic_mixed") or rng.random() < 0.30:
        groove_r = radius * rng.uniform(0.40, 0.51)
        groove_w = rng.uniform(2.0, 4.2)
        groove = np.exp(-(((dist - groove_r) / groove_w) ** 2))
        sign = 1.0 if dark_face else -1.0
        canvas = np.clip(canvas + sign * groove[..., None] * rng.uniform(12, 34), 0, 255)

    return canvas, {
        "dark_face": dark_face,
        "material": material,
        "light_ang": light_ang,
        "ring_w": ring_w,
    }


_ZONE_COLORS: tuple[tuple[int, int, int], ...] = (
    (38, 128, 62),  # green
    (52, 158, 84),
    (196, 44, 40),  # red
    (226, 180, 40),  # yellow
    (40, 92, 172),  # blue
    (222, 112, 32),  # orange
)


def _draw_pressure_gauge_face(
    canvas: np.ndarray,
    cx: float,
    cy: float,
    radius: float,
    needle_deg: float,
    dark_face: bool,
    rng: np.random.Generator,
) -> tuple[np.ndarray, str]:
    """Draw a partial-sweep gauge face: filled zones, limit mark, graded ticks, and print.

    Filled sectors reach from the pivot outwards, so they compete with the needle for the
    direction estimate. A share of them is placed over the needle on purpose.
    """
    S = CANVAS_SIZE
    overlay = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)
    v = int(rng.uniform(205, 250) if dark_face else rng.uniform(16, 62))
    ink = (v, v, min(255, v + 3), int(rng.uniform(205, 252)))

    span_deg = float(rng.uniform(250.0, 280.0)) if rng.random() < 0.8 else float(rng.uniform(90.0, 250.0))
    mid_deg = float(rng.uniform(-10.0, 10.0)) if rng.random() < 0.75 else float(rng.uniform(0.0, 360.0))
    start_deg = mid_deg - span_deg / 2.0

    def sector(r_out: float, r_in: float, a0: float, a1: float, fill: tuple[int, ...]) -> None:
        angles = np.linspace(a0, a1, max(8, int(abs(a1 - a0) / 3.0)))
        outer = [_clock_unit(float(a)) for a in angles]
        pts = [(cx + r_out * ux, cy + r_out * uy) for ux, uy in outer]
        pts += [(cx + r_in * ux, cy + r_in * uy) for ux, uy in reversed(outer)]
        draw.polygon(pts, fill=fill)

    # Coloured zones: filled sectors from the pivot, or bands near the rim
    zone_r = rng.random()
    if zone_r < 0.85:
        filled = zone_r < 0.62
        for _ in range(int(rng.choice([1, 1, 1, 2, 3]))):
            width = float(rng.uniform(18.0, 120.0))
            if rng.random() < 0.40:
                a0 = needle_deg - width * float(rng.uniform(-0.1, 1.1))
            else:
                a0 = start_deg + float(rng.uniform(0.0, max(span_deg - width, 1.0)))
            color = _ZONE_COLORS[int(rng.integers(0, len(_ZONE_COLORS)))]
            fill = (*color, int(rng.uniform(170, 255)))
            if filled:
                r_in = radius * float(rng.uniform(0.08, 0.25)) if rng.random() < 0.25 else 0.0
                sector(radius * float(rng.uniform(0.32, 0.72)), r_in, a0, a0 + width, fill)
            else:
                r_out = radius * float(rng.uniform(0.70, 0.96))
                sector(r_out, r_out - radius * float(rng.uniform(0.05, 0.16)), a0, a0 + width, fill)

    # Graded ticks with heavy blocks at the numbered marks
    n_major = int(rng.choice([2, 3, 4, 4, 5, 6, 8, 10]))
    sub = int(rng.choice([2, 5, 10, 10]))
    r_out = radius * float(rng.uniform(0.86, 0.96))
    minor_len = radius * float(rng.uniform(0.06, 0.12))
    major_len = minor_len * float(rng.uniform(1.3, 2.2))
    minor_w = max(1, round(radius * rng.uniform(0.010, 0.018)))
    major_w = max(2, round(radius * rng.uniform(0.018, 0.045)))
    n_ticks = n_major * sub
    for i in range(n_ticks + 1):
        ux, uy = _clock_unit(start_deg + span_deg * i / n_ticks)
        major = i % sub == 0
        r_in = r_out - (major_len if major else minor_len)
        draw.line(
            [(cx + r_in * ux, cy + r_in * uy), (cx + r_out * ux, cy + r_out * uy)],
            fill=ink,
            width=major_w if major else minor_w,
        )

    # Single coloured limit mark at the rim
    if rng.random() < 0.45:
        ux, uy = _clock_unit(start_deg + span_deg * float(rng.uniform(0.3, 1.0)))
        r_in = r_out - radius * float(rng.uniform(0.15, 0.28))
        draw.line(
            [(cx + r_in * ux, cy + r_in * uy), (cx + r_out * ux, cy + r_out * uy)],
            fill=(int(rng.uniform(170, 225)), int(rng.uniform(25, 60)), int(rng.uniform(25, 60)), 245),
            width=max(2, round(radius * rng.uniform(0.03, 0.06))),
        )

    def text(txt: str, x: float, y: float, size: float, family: str = "sans") -> None:
        font = _get_font(family, max(8, int(size)), rng)
        bbox = draw.textbbox((0, 0), txt, font=font)
        draw.text(
            (x - (bbox[0] + bbox[2]) / 2, y - (bbox[1] + bbox[3]) / 2), txt, fill=ink, font=font
        )

    num_r = r_out - major_len - radius * float(rng.uniform(0.10, 0.17))
    num_size = radius * float(rng.uniform(0.13, 0.22))
    family = str(rng.choice(["condensed", "sans", "sans"]))
    unit_step = float(rng.choice([0.2, 0.5, 1, 1, 1, 2, 5, 10, 20]))
    for k in range(n_major + 1):
        ux, uy = _clock_unit(start_deg + span_deg * k / n_major)
        text(f"{k * unit_step:g}", cx + num_r * ux, cy + num_r * uy, num_size, family)

    # Unit, maker, serial, and fixing screws, mostly in the gap below the pivot
    if rng.random() < 0.85:
        unit = str(rng.choice(["bar", "bar", "psi", "kPa", "MPa", "°C", "mbar"]))
        text(unit, cx, cy + radius * float(rng.uniform(0.42, 0.75)), radius * float(rng.uniform(0.10, 0.18)))
    if rng.random() < 0.65:
        letters = "".join(chr(65 + int(c)) for c in rng.integers(0, 26, int(rng.integers(4, 9))))
        text(letters, cx, cy + radius * float(rng.uniform(0.28, 0.45)), radius * float(rng.uniform(0.09, 0.16)))
    if rng.random() < 0.45:
        serial = "".join(str(int(d)) for d in rng.integers(0, 10, int(rng.integers(5, 10))))
        text(serial, cx, cy + radius * float(rng.uniform(0.18, 0.30)), radius * float(rng.uniform(0.07, 0.12)), "mono")
    canvas = _alpha_composite(canvas, np.array(overlay))
    if rng.random() < 0.45:
        sep = radius * float(rng.uniform(0.12, 0.28))
        sy = cy + radius * float(rng.uniform(0.40, 0.62))
        screw_r = max(2, round(radius * rng.uniform(0.03, 0.06)))
        shade = float(rng.uniform(95, 190))
        for side in (-1.0, 1.0):
            center = (round(cx + side * sep), round(sy))
            cv2.circle(canvas, center, screw_r, (shade, shade, shade), -1, lineType=cv2.LINE_AA)
            cv2.circle(canvas, center, screw_r, (50.0, 50.0, 50.0), 1, lineType=cv2.LINE_AA)
    return canvas, "partial_sweep"


def _draw_scale_and_numerals(
    canvas: np.ndarray,
    effective_style: str,
    cx: float,
    cy: float,
    radius: float,
    meta: dict,
    rng: np.random.Generator,
    needle_deg: float = 0.0,
) -> tuple[np.ndarray, str]:
    """Draw ticks, chapter rings, color zones, and numerals with diverse scale types."""
    if effective_style == "pressure_gauge":
        return _draw_pressure_gauge_face(canvas, cx, cy, radius, needle_deg, meta["dark_face"], rng)
    S = CANVAS_SIZE
    dark_face = meta["dark_face"]
    overlay = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)

    if dark_face:
        ink_rgb = (
            int(rng.uniform(215, 252)),
            int(rng.uniform(215, 250)),
            int(rng.uniform(195, 245)),
        )
    elif effective_style in ("rust_corroded", "yellowed_dirty"):
        v = int(rng.uniform(42, 96))
        ink_rgb = (v + 12, v + 5, v)
    elif effective_style == "blue_needle" and rng.random() < 0.25:
        ink_rgb = (24, 42, 88)
    else:
        v = int(rng.uniform(16, 60))
        ink_rgb = (v, v, v + 3)

    worn_print = effective_style in ("rust_corroded", "yellowed_dirty") or rng.random() < 0.18
    base_alpha = int(rng.uniform(155, 225)) if worn_print else int(rng.uniform(215, 252))

    # Zero orientation and direction
    if effective_style in ("meter_cluster_teardrop", "utility_plastic_mixed"):
        face_zero_deg = float(rng.uniform(-7.0, 7.0)) if rng.random() < 0.80 else float(rng.uniform(0, 360))
        ccw = bool(rng.random() < 0.15)
    else:
        face_zero_deg = float(rng.uniform(-8.0, 8.0)) if rng.random() < 0.45 else float(rng.uniform(0, 360))
        ccw = bool(rng.random() < 0.28)

    # Optional colored arc zones
    if effective_style in ("painted_metal", "ticks_only_minimal", "white_on_black") and rng.random() < 0.28:
        zone_r = radius * rng.uniform(0.82, 0.91)
        zone_w = max(3, int(radius * rng.uniform(0.05, 0.11)))
        bbox = [cx - zone_r, cy - zone_r, cx + zone_r, cy + zone_r]
        for a0, a1, col in (
            (rng.uniform(0, 110), rng.uniform(135, 225), (42, 162, 74, 175)),
            (rng.uniform(210, 260), rng.uniform(270, 315), (225, 175, 35, 185)),
            (rng.uniform(295, 330), rng.uniform(345, 395), (212, 46, 40, 195)),
        ):
            if rng.random() < 0.7:
                draw.arc(bbox, start=a0, end=a1, fill=col, width=zone_w)

    # Optional chapter ring
    if effective_style in ("enamel_classic", "black_on_white", "blue_needle") and rng.random() < 0.50:
        cr = radius * rng.uniform(0.85, 0.93)
        draw.ellipse(
            [cx - cr, cy - cr, cx + cr, cy + cr],
            outline=(*ink_rgb, base_alpha),
            width=max(1, int(S * 0.006)),
        )

    # Scale mode: 0-9, 0-10 (partial/full arc), 0-100, every_other_tick, ticks_only
    if effective_style == "ticks_only_minimal":
        scale_kind = "ticks_only"
    elif effective_style == "meter_cluster_teardrop":
        scale_kind = str(rng.choice(["0_9", "0_9", "0_9", "0_9_every_other"]))
    elif effective_style == "cropped_occluded" and rng.random() < 0.35:
        scale_kind = "ticks_only"
    else:
        scale_kind = str(
            rng.choice(
                [
                    "0_9",
                    "0_9",
                    "0_10_arc",
                    "0_100",
                    "0_9_every_other",
                    "0_100_every_other",
                    "ticks_only",
                ]
            )
        )

    # Span and tick count
    if scale_kind == "0_10_arc":
        span_deg = float(rng.uniform(260.0, 310.0))
        start_deg = float(rng.uniform(200.0, 235.0))
        n_major = 11  # 0..10 inclusive
        sub_per_major = int(rng.choice([1, 2, 5]))
        n_ticks = (n_major - 1) * sub_per_major + 1
        for i in range(n_ticks):
            if worn_print and rng.random() < 0.07:
                continue
            frac = i / max(n_ticks - 1, 1)
            t_deg = start_deg + frac * span_deg
            ux, uy = _clock_unit(t_deg)
            is_major = i % sub_per_major == 0
            r_in = radius * (rng.uniform(0.80, 0.86) if is_major else 0.89)
            w = max(2, int(radius * (0.030 if is_major else 0.015)))
            a_here = int(base_alpha * rng.uniform(0.45, 1.0)) if worn_print else base_alpha
            draw.line(
                [(cx + r_in * ux, cy + r_in * uy), (cx + radius * 0.97 * ux, cy + radius * 0.97 * uy)],
                fill=(*ink_rgb, a_here),
                width=w,
            )
    else:
        if effective_style == "meter_cluster_teardrop":
            n_ticks = int(rng.choice([10, 10, 10, 20, 50]))
        elif scale_kind == "0_100" or scale_kind == "0_100_every_other":
            n_ticks = int(rng.choice([20, 50, 100]))
        elif scale_kind == "ticks_only":
            n_ticks = int(rng.choice([10, 20, 40, 50, 100]))
        else:
            n_ticks = int(rng.choice([10, 20, 50]))

        r_outer = radius * 0.97
        for i in range(n_ticks):
            if worn_print and rng.random() < 0.06:
                continue
            t_deg = face_zero_deg + (-1.0 if ccw else 1.0) * (i * 360.0 / n_ticks)
            ux, uy = _clock_unit(t_deg)
            is_major = (n_ticks == 10) or (i % max(1, n_ticks // 10) == 0)
            is_mid = (n_ticks >= 20) and (i % max(1, n_ticks // 20) == 0) and not is_major
            if is_major:
                r_in = radius * rng.uniform(0.81, 0.87)
                w = max(2, int(radius * rng.uniform(0.024, 0.038)))
            elif is_mid:
                r_in = radius * 0.88
                w = max(1, int(radius * 0.020))
            else:
                r_in = radius * 0.90
                w = max(1, int(radius * 0.014))
            a_here = int(base_alpha * rng.uniform(0.45, 1.0)) if worn_print else base_alpha
            draw.line(
                [(cx + r_in * ux, cy + r_in * uy), (cx + r_outer * ux, cy + r_outer * uy)],
                fill=(*ink_rgb, a_here),
                width=w,
            )

    # Numerals
    if scale_kind != "ticks_only":
        if effective_style == "meter_cluster_teardrop":
            font_fam = "condensed" if rng.random() < 0.78 else "sans"
            num_r = radius * rng.uniform(0.67, 0.74)
            font_sz = int(radius * rng.uniform(0.29, 0.37))
        elif effective_style == "enamel_classic":
            font_fam = "serif" if rng.random() < 0.70 else "sans"
            num_r = radius * rng.uniform(0.63, 0.71)
            font_sz = int(radius * rng.uniform(0.19, 0.27))
        else:
            font_fam = str(rng.choice(["condensed", "sans", "serif", "mono"]))
            num_r = radius * rng.uniform(0.63, 0.73)
            font_sz = int(radius * rng.uniform(0.20, 0.31))

        if scale_kind in ("0_100", "0_100_every_other"):
            font_sz = int(font_sz * 0.78)

        font = _get_font(font_fam, max(11, font_sz), rng)

        if scale_kind == "0_10_arc":
            every_other = bool(rng.random() < 0.40)
            indices = range(0, 11, 2) if every_other else range(11)
            for k in indices:
                if worn_print and rng.random() < 0.12:
                    continue
                t_deg = start_deg + (k / 10.0) * span_deg
                ux, uy = _clock_unit(t_deg)
                txt = str(k)
                bbox = draw.textbbox((0, 0), txt, font=font)
                tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
                a_here = int(base_alpha * rng.uniform(0.38, 1.0)) if worn_print else base_alpha
                draw.text(
                    (cx + num_r * ux - tw / 2 - bbox[0], cy + num_r * uy - th / 2 - bbox[1]),
                    txt,
                    fill=(*ink_rgb, a_here),
                    font=font,
                )
        else:
            if scale_kind == "0_9":
                items = [(k, str(k)) for k in range(10)]
            elif scale_kind == "0_9_every_other":
                items = [(k, str(k)) for k in range(0, 10, 2)]
            elif scale_kind == "0_100":
                items = [(k, str(k * 10)) for k in range(10)]
            else:  # 0_100_every_other
                items = [(k, str(k * 10)) for k in range(0, 10, 2)]

            for k, txt in items:
                if worn_print and rng.random() < 0.12:
                    continue
                t_deg = face_zero_deg + (-1.0 if ccw else 1.0) * (k * 36.0)
                ux, uy = _clock_unit(t_deg)
                bbox = draw.textbbox((0, 0), txt, font=font)
                tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
                a_here = int(base_alpha * rng.uniform(0.35, 1.0)) if worn_print else base_alpha
                draw.text(
                    (cx + num_r * ux - tw / 2 - bbox[0], cy + num_r * uy - th / 2 - bbox[1]),
                    txt,
                    fill=(*ink_rgb, a_here),
                    font=font,
                )

    # Unevenly worn print: erase irregular faded blotches from the scale overlay
    overlay_np = np.array(overlay)
    if worn_print:
        wear_lo = cv2.resize(
            rng.uniform(0.25, 1.15, (10, 10)).astype(np.float32), (S, S), interpolation=cv2.INTER_CUBIC
        )
        overlay_np[..., 3] = np.clip(overlay_np[..., 3].astype(np.float32) * wear_lo, 0, 255).astype(
            np.uint8
        )

    # Tiny center gauge micro-text on non-teardrop gauges
    if effective_style not in ("meter_cluster_teardrop", "ticks_only_minimal") and rng.random() < 0.35:
        ov2 = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        d2 = ImageDraw.Draw(ov2)
        mfont = _get_font("sans", max(10, int(radius * 0.12)), rng)
        mtxt = str(rng.choice(["x0.1", "BAR", "L/h", "°C", "m³", "CL1", "kPa"]))
        bbox = d2.textbbox((0, 0), mtxt, font=mfont)
        tw = bbox[2] - bbox[0]
        d2.text((cx - tw / 2, cy + radius * 0.25), mtxt, fill=(*ink_rgb, 170), font=mfont)
        canvas = _alpha_composite(canvas, overlay_np)
        return _alpha_composite(canvas, np.array(ov2)), scale_kind

    return _alpha_composite(canvas, overlay_np), scale_kind


@dataclass
class NeedleSpec:
    shape: str  # teardrop, straight_tapered, arrow, counterweight, bent_tip, lancet, bar
    tip_radius: float
    hub_radius: float
    color_rgb: tuple[float, float, float]
    tail_radius: float
    hub_style: str  # plain_hub, dark_cap, slotted_screw, phillips_screw, rivet
    counterweight_kind: str = "disc"  # disc, ring, spade
    bend_sign: float = 1.0
    bend_offset: float = 0.0


def _pick_needle_color(effective_style: str, dark_face: bool, rng: np.random.Generator) -> tuple[float, float, float]:
    if effective_style == "meter_cluster_teardrop":
        return (rng.uniform(185, 242), rng.uniform(28, 80), rng.uniform(22, 68))
    if effective_style == "blue_needle":
        if dark_face:
            return (rng.uniform(75, 130), rng.uniform(145, 205), rng.uniform(220, 252))
        return (rng.uniform(18, 56), rng.uniform(44, 108), rng.uniform(135, 215))
    if effective_style == "green_needle":
        if dark_face:
            return (rng.uniform(55, 110), rng.uniform(195, 245), rng.uniform(95, 155))
        return (rng.uniform(18, 62), rng.uniform(118, 182), rng.uniform(42, 95))
    if effective_style == "orange_high_vis":
        return (rng.uniform(225, 252), rng.uniform(86, 146), rng.uniform(14, 48))
    if effective_style == "brass_vintage":
        return (rng.uniform(24, 62), rng.uniform(18, 42), rng.uniform(16, 36))
    if effective_style == "black_on_white":
        v = rng.uniform(14, 48)
        return (v, v, v + rng.uniform(0, 6))
    if effective_style == "white_on_black":
        pal = [
            (rng.uniform(220, 252), rng.uniform(220, 250), rng.uniform(210, 244)),  # white
            (rng.uniform(225, 252), rng.uniform(68, 132), rng.uniform(20, 50)),  # orange
            (rng.uniform(208, 246), rng.uniform(32, 68), rng.uniform(26, 56)),  # red
            (rng.uniform(230, 252), rng.uniform(200, 236), rng.uniform(40, 88)),  # yellow
        ]
        return pal[int(rng.integers(0, len(pal)))]
    if effective_style == "rust_corroded":
        pal = [
            (rng.uniform(118, 165), rng.uniform(46, 78), rng.uniform(24, 48)),  # rust brown-orange
            (rng.uniform(155, 205), rng.uniform(42, 76), rng.uniform(32, 58)),  # faded red
            (rng.uniform(32, 68), rng.uniform(28, 56), rng.uniform(24, 48)),  # oxidized dark
        ]
        return pal[int(rng.integers(0, len(pal)))]

    if effective_style == "pressure_gauge" and not dark_face and rng.random() < 0.75:
        v = rng.uniform(14, 52)
        return (v, v, v + rng.uniform(0, 6))

    # Mixed styles
    if dark_face:
        pal = [
            (rng.uniform(220, 252), rng.uniform(55, 125), rng.uniform(22, 55)),
            (rng.uniform(220, 250), rng.uniform(220, 248), rng.uniform(212, 244)),
            (rng.uniform(230, 252), rng.uniform(195, 235), rng.uniform(45, 90)),
        ]
    else:
        pal = [
            (rng.uniform(185, 240), rng.uniform(28, 78), rng.uniform(22, 66)),  # red
            (rng.uniform(185, 240), rng.uniform(28, 78), rng.uniform(22, 66)),  # red (weighted)
            (rng.uniform(16, 50), rng.uniform(18, 52), rng.uniform(22, 58)),  # black
            (rng.uniform(22, 58), rng.uniform(48, 108), rng.uniform(138, 210)),  # blue
        ]
    return pal[int(rng.integers(0, len(pal)))]


def _choose_needle_spec(
    effective_style: str, radius: float, dark_face: bool, rng: np.random.Generator
) -> NeedleSpec:
    col = _pick_needle_color(effective_style, dark_face, rng)

    if effective_style == "meter_cluster_teardrop":
        return NeedleSpec(
            shape="teardrop",
            tip_radius=radius * rng.uniform(0.84, 0.94),
            hub_radius=radius * rng.uniform(0.36, 0.46),
            color_rgb=col,
            tail_radius=0.0,
            hub_style="plain_hub",
        )

    if effective_style == "pressure_gauge":
        long_tail = rng.random() < 0.80
        return NeedleSpec(
            shape="long_tail" if long_tail else str(rng.choice(["straight_tapered", "counterweight", "arrow"])),
            tip_radius=radius * rng.uniform(0.72, 0.93),
            hub_radius=radius * rng.uniform(0.08, 0.17),
            color_rgb=col,
            tail_radius=radius * (rng.uniform(0.26, 0.60) if long_tail else rng.uniform(0.14, 0.34)),
            hub_style=str(rng.choice(["rivet", "rivet", "domed_collar", "dark_cap", "slotted_screw", "plain_hub"])),
            counterweight_kind=str(rng.choice(["disc", "ring", "spade"])),
        )

    if effective_style == "utility_plastic_mixed":
        shape = str(
            rng.choice(
                [
                    "teardrop",
                    "straight_tapered",
                    "counterweight",
                    "arrow",
                    "bent_tip",
                    "sword",
                    "half_disc_target",
                    "bulbous_tail",
                    "magnet_bar",
                ]
            )
        )
    elif effective_style in ("enamel_classic", "brass_vintage", "dual_ring_gauge"):
        shape = str(
            rng.choice(
                [
                    "straight_tapered",
                    "counterweight",
                    "arrow",
                    "lancet",
                    "bent_tip",
                    "sword",
                    "spade_tip",
                    "skeleton_ring",
                    "half_disc_target",
                ]
            )
        )
    else:
        shape = str(
            rng.choice(
                [
                    "teardrop",
                    "straight_tapered",
                    "straight_tapered",
                    "arrow",
                    "counterweight",
                    "counterweight",
                    "bent_tip",
                    "lancet",
                    "bar",
                    "sword",
                    "spade_tip",
                    "skeleton_ring",
                    "half_disc_target",
                    "half_disc_target",
                    "bulbous_tail",
                    "bulbous_tail",
                    "magnet_bar",
                ]
            )
        )

    all_hubs = [
        "slotted_screw",
        "phillips_screw",
        "rivet",
        "dark_cap",
        "plain_hub",
        "hex_nut",
        "domed_collar",
    ]
    if shape == "teardrop":
        hub_r = radius * rng.uniform(0.33, 0.45)
        tail_r = 0.0
        hub_style = str(rng.choice(["plain_hub", "plain_hub", "rivet", "dark_cap", "domed_collar"]))
    elif shape == "half_disc_target":
        hub_r = radius * rng.uniform(0.46, 0.64)
        tail_r = 0.0
        hub_style = str(rng.choice(["plain_hub", "rivet", "dark_cap"]))
    elif shape in ("bulbous_tail", "magnet_bar"):
        hub_r = radius * rng.uniform(0.22, 0.34)
        tail_r = radius * rng.uniform(0.44, 0.68)
        hub_style = str(rng.choice(["plain_hub", "rivet", "dark_cap"]))
    elif shape == "counterweight":
        hub_r = radius * rng.uniform(0.15, 0.24)
        tail_r = radius * rng.uniform(0.24, 0.36)
        hub_style = str(rng.choice(all_hubs))
    else:
        hub_r = radius * rng.uniform(0.14, 0.25)
        tail_r = radius * rng.uniform(0.12, 0.26) if rng.random() < 0.65 else 0.0
        hub_style = str(rng.choice(all_hubs))

    return NeedleSpec(
        shape=shape,
        tip_radius=radius * rng.uniform(0.80, 0.93),
        hub_radius=hub_r,
        color_rgb=col,
        tail_radius=tail_r,
        hub_style=hub_style,
        counterweight_kind=str(rng.choice(["disc", "ring", "spade"])),
        bend_sign=1.0 if rng.random() < 0.5 else -1.0,
        bend_offset=float(radius * rng.uniform(0.025, 0.050)),
    )


def _draw_needle_mask(
    cx: float,
    cy: float,
    angle_deg: float,
    spec: NeedleSpec,
    rng: np.random.Generator,
) -> tuple[np.ndarray, float]:
    """Rasterize anti-aliased needle + hub + counterweight mask on 256x256 canvas."""
    S = CANVAS_SIZE
    ux, uy = _clock_unit(angle_deg)
    px, py = -uy, ux  # perpendicular

    def pt(along: float, across: float) -> list[float]:
        return [cx + along * ux + across * px, cy + along * uy + across * py]

    L = spec.tip_radius
    hr = spec.hub_radius
    tail = spec.tail_radius

    mask = np.zeros((S, S), dtype=np.uint8)

    if spec.shape == "teardrop":
        tip_half_w = rng.uniform(1.8, 4.0)
        sin_t = min(0.95, hr / max(L, hr + 1.0))
        tan_along = hr * sin_t
        tan_across = hr * math.sqrt(max(0.0, 1.0 - sin_t * sin_t))
        verts = [
            pt(tan_along, tan_across),
            pt(L - tip_half_w * 0.55, tip_half_w),
            pt(L, tip_half_w * 0.35),
            pt(L, -tip_half_w * 0.35),
            pt(L - tip_half_w * 0.55, -tip_half_w),
            pt(tan_along, -tan_across),
            pt(0.0, 0.0),
        ]
    elif spec.shape == "straight_tapered":
        base_w = hr * rng.uniform(0.34, 0.62)
        tip_w = rng.uniform(1.0, 2.4)
        tail_w = base_w * rng.uniform(0.75, 1.15)
        verts = [
            pt(-tail, tail_w),
            pt(0.0, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(0.0, -base_w),
            pt(-tail, -tail_w),
        ]
    elif spec.shape == "arrow":
        shaft_w = hr * rng.uniform(0.22, 0.36)
        head_start = L * rng.uniform(0.64, 0.76)
        head_w = shaft_w * rng.uniform(2.0, 2.9)
        verts = [
            pt(-tail, shaft_w * 1.25),
            pt(head_start, shaft_w),
            pt(head_start, head_w),
            pt(L, 0.8),
            pt(L, -0.8),
            pt(head_start, -head_w),
            pt(head_start, -shaft_w),
            pt(-tail, -shaft_w * 1.25),
        ]
    elif spec.shape == "counterweight":
        base_w = hr * rng.uniform(0.26, 0.42)
        tip_w = rng.uniform(1.0, 2.2)
        tail_w = base_w * rng.uniform(1.1, 1.4)
        verts = [
            pt(-tail, tail_w),
            pt(0.0, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(0.0, -base_w),
            pt(-tail, -tail_w),
        ]
    elif spec.shape == "bent_tip":
        # Pointer with a crisp slight bend near its distal third, tip landing cleanly at (L, 0)
        base_w = hr * rng.uniform(0.30, 0.46)
        tip_w = rng.uniform(1.1, 2.0)
        off = spec.bend_sign * spec.bend_offset
        t_vals = [0.0, 0.42, 0.66, 0.80, 0.92, 1.0]
        c_offs = [0.0, 0.0, off * 0.35, off * 1.0, off * 0.45, 0.0]
        widths = [base_w, base_w * 0.74, base_w * 0.58, base_w * 0.44, base_w * 0.28, tip_w]
        left_pts = [pt(-tail, base_w * 0.88)] + [
            pt(t * L, co + w) for t, co, w in zip(t_vals, c_offs, widths)
        ]
        right_pts = [
            pt(t * L, co - w) for t, co, w in reversed(list(zip(t_vals, c_offs, widths)))
        ] + [pt(-tail, -base_w * 0.88)]
        verts = left_pts + right_pts
    elif spec.shape == "lancet":
        mid_w = hr * rng.uniform(0.45, 0.72)
        mid_along = L * rng.uniform(0.28, 0.42)
        base_w = hr * rng.uniform(0.25, 0.40)
        verts = [
            pt(-tail, base_w * 1.1),
            pt(0.0, base_w),
            pt(mid_along, mid_w),
            pt(L, 1.0),
            pt(L, -1.0),
            pt(mid_along, -mid_w),
            pt(0.0, -base_w),
            pt(-tail, -base_w * 1.1),
        ]
    elif spec.shape == "sword":
        # Broad dauphine/sword blade widest near 22% along the shaft
        blade_w = hr * rng.uniform(0.55, 0.85)
        shoulder = L * rng.uniform(0.18, 0.30)
        verts = [
            pt(-tail, hr * 0.28),
            pt(shoulder, blade_w),
            pt(L, 0.9),
            pt(L, -0.9),
            pt(shoulder, -blade_w),
            pt(-tail, -hr * 0.28),
        ]
    elif spec.shape == "spade_tip":
        # Slender shaft with a diamond/spade flare near the distal tip
        shaft_w = hr * rng.uniform(0.20, 0.32)
        spade_a = L * rng.uniform(0.56, 0.68)
        spade_mid = L * rng.uniform(0.74, 0.84)
        spade_w = shaft_w * rng.uniform(2.2, 3.1)
        verts = [
            pt(-tail, shaft_w * 1.15),
            pt(spade_a, shaft_w),
            pt(spade_mid, spade_w),
            pt(L, 0.9),
            pt(L, -0.9),
            pt(spade_mid, -spade_w),
            pt(spade_a, -shaft_w),
            pt(-tail, -shaft_w * 1.15),
        ]
    elif spec.shape == "skeleton_ring":
        # Tapered pointer with an open circular ring window along the shaft
        base_w = hr * rng.uniform(0.36, 0.56)
        tip_w = rng.uniform(1.1, 2.2)
        verts = [
            pt(-tail, base_w * 0.95),
            pt(0.0, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(0.0, -base_w),
            pt(-tail, -base_w * 0.95),
        ]
    elif spec.shape == "half_disc_target":
        # Rotary inductive/optical pulse target: circular disc with small protruding arrow tip
        tip_w = rng.uniform(1.2, 2.4)
        base_w = hr * rng.uniform(0.32, 0.50)
        verts = [
            pt(hr * 0.4, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(hr * 0.4, -base_w),
        ]
    elif spec.shape == "long_tail":
        # Pressure-gauge pointer: thin tapered tip, tail wider than the blade with a round end
        tail_w = hr * rng.uniform(0.40, 0.80)
        neck_w = tail_w * rng.uniform(0.55, 1.0)
        base_w = hr * rng.uniform(0.30, 0.60)
        tip_w = rng.uniform(0.8, 2.0)
        verts = [
            pt(-tail, tail_w),
            pt(0.0, neck_w),
            pt(0.0, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(0.0, -base_w),
            pt(0.0, -neck_w),
            pt(-tail, -tail_w),
        ]
        tail_end = pt(-tail, 0.0)
        cv2.circle(
            mask, (round(tail_end[0]), round(tail_end[1])), max(2, round(tail_w)), 255, -1, lineType=cv2.LINE_AA
        )
    elif spec.shape == "bulbous_tail":
        # Chunky 3D plastic pointer with a large bulbous tail cylinder visually wider than the tip
        base_w = hr * rng.uniform(0.55, 0.82)
        tip_w = rng.uniform(1.4, 3.0)
        verts = [
            pt(-tail * 0.80, base_w * 1.15),
            pt(0.0, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(0.0, -base_w),
            pt(-tail * 0.80, -base_w * 1.15),
        ]
    elif spec.shape == "magnet_bar":
        # Tapered arrow pointer carrying a wide rectangular inductive magnet bar on the tail
        base_w = hr * rng.uniform(0.70, 1.05)
        tip_w = rng.uniform(1.2, 2.6)
        tail_w = base_w * rng.uniform(1.15, 1.45)
        verts = [
            pt(-tail, tail_w),
            pt(-tail * 0.10, tail_w),
            pt(0.0, base_w),
            pt(L, tip_w),
            pt(L, -tip_w),
            pt(0.0, -base_w),
            pt(-tail * 0.10, -tail_w),
            pt(-tail, -tail_w),
        ]
    else:  # bar
        bar_w = hr * rng.uniform(0.28, 0.44)
        verts = [
            pt(-tail, bar_w),
            pt(L, bar_w * 0.82),
            pt(L, -bar_w * 0.82),
            pt(-tail, -bar_w),
        ]

    cv2.fillPoly(mask, [np.round(np.array(verts, dtype=np.float32)).astype(np.int32)], 255, lineType=cv2.LINE_AA)
    if spec.shape == "skeleton_ring":
        ring_pos = L * rng.uniform(0.46, 0.62)
        ring_cx = cx + ring_pos * ux
        ring_cy = cy + ring_pos * uy
        ring_r = max(5, round(hr * rng.uniform(0.55, 0.78)))
        cv2.circle(mask, (round(ring_cx), round(ring_cy)), ring_r, 255, -1, lineType=cv2.LINE_AA)
        cv2.circle(mask, (round(ring_cx), round(ring_cy)), max(2, round(ring_r * 0.52)), 0, -1, lineType=cv2.LINE_AA)
    elif spec.shape == "bulbous_tail":
        tail_cx = cx - tail * 0.72 * ux
        tail_cy = cy - tail * 0.72 * uy
        tail_cap_r = max(6, round(hr * rng.uniform(0.85, 1.25)))
        cv2.circle(mask, (round(tail_cx), round(tail_cy)), tail_cap_r, 255, -1, lineType=cv2.LINE_AA)
    cv2.circle(mask, (round(cx), round(cy)), round(hr), 255, -1, lineType=cv2.LINE_AA)

    # Counterweight tail ornament on opposite side of hub
    if spec.shape == "counterweight" and tail > 1.0:
        cw_cx = cx - tail * 0.88 * ux
        cw_cy = cy - tail * 0.88 * uy
        cw_r = hr * rng.uniform(0.65, 1.05)
        if spec.counterweight_kind == "disc":
            cv2.circle(mask, (round(cw_cx), round(cw_cy)), max(3, round(cw_r)), 255, -1, lineType=cv2.LINE_AA)
        elif spec.counterweight_kind == "ring":
            cv2.circle(mask, (round(cw_cx), round(cw_cy)), max(4, round(cw_r)), 255, -1, lineType=cv2.LINE_AA)
            cv2.circle(mask, (round(cw_cx), round(cw_cy)), max(2, round(cw_r * 0.48)), 0, -1, lineType=cv2.LINE_AA)
        else:  # spade / crescent tail
            spade = [
                pt(-tail * 0.65, hr * 0.35),
                pt(-tail * 1.08, hr * 0.95),
                pt(-tail * 1.18, 0.0),
                pt(-tail * 1.08, -hr * 0.95),
                pt(-tail * 0.65, -hr * 0.35),
            ]
            cv2.fillPoly(mask, [np.round(np.array(spade, dtype=np.float32)).astype(np.int32)], 255, lineType=cv2.LINE_AA)

    return mask, hr


def _draw_needle_and_hub(
    canvas: np.ndarray,
    cx: float,
    cy: float,
    angle_deg: float,
    spec: NeedleSpec,
    light_ang: float,
    rng: np.random.Generator,
) -> np.ndarray:
    """Render cast shadow, shaded needle body, specular highlight, and pivot hardware."""
    S = CANVAS_SIZE
    mask, hr = _draw_needle_mask(cx, cy, angle_deg, spec, rng)

    # 1) Directional cast shadow on dial face
    shadow_dist = rng.uniform(2.5, 8.0)
    sx = -math.cos(light_ang) * shadow_dist
    sy = -math.sin(light_ang) * shadow_dist
    M_sh = np.array([[1.0, 0.0, sx], [0.0, 1.0, sy]], dtype=np.float32)
    shadow_mask = cv2.warpAffine(mask, M_sh, (S, S), flags=cv2.INTER_LINEAR)
    sh_blur = int(rng.choice([5, 7, 9, 11]))
    shadow_mask = cv2.GaussianBlur(shadow_mask, (sh_blur, sh_blur), 0).astype(np.float32) / 255.0
    shadow_alpha = shadow_mask * rng.uniform(0.18, 0.46)
    canvas = canvas * (1.0 - shadow_alpha[..., None])

    # 2) Shaded needle body
    dx = _XX - cx
    dy = _YY - cy
    dist = np.sqrt(dx * dx + dy * dy)
    ux, uy = _clock_unit(angle_deg)
    px, py = -uy, ux
    along = dx * ux + dy * uy
    across = dx * px + dy * py

    body = np.empty((S, S, 3), dtype=np.float32)
    body[:] = np.array(spec.color_rgb, dtype=np.float32)

    light_dx = math.cos(light_ang)
    light_dy = math.sin(light_ang)
    if spec.shape == "teardrop":
        dome_r = np.clip(dist / max(hr, 1.0), 0.0, 1.5)
        rim_shade = np.exp(-(((dist - hr * 0.92) / max(hr * 0.14, 1.5)) ** 2))
        body = body - rim_shade[..., None] * rng.uniform(18, 44)
        lit = ((dx * light_dx + dy * light_dy) / max(hr * 1.4, 1.0)).clip(-1.0, 1.0)
        body = body + lit[..., None] * rng.uniform(10, 26)
        center_glow = np.exp(-((dome_r * 1.2) ** 2)) * rng.uniform(6, 18)
        body = body + center_glow[..., None]
    else:
        side_shade = np.tanh(across / max(hr * 0.25, 2.0)) * rng.uniform(10, 24)
        body = body + side_shade[..., None]

    # Specular needle reflection
    if rng.random() < 0.78:
        glint_x = cx + light_dx * hr * rng.uniform(0.22, 0.55)
        glint_y = cy + light_dy * hr * rng.uniform(0.22, 0.55)
        glint_r = hr * rng.uniform(0.22, 0.52)
        glint = np.exp(-(((_XX - glint_x) ** 2 + (_YY - glint_y) ** 2) / (2 * glint_r * glint_r)))
        blade_mask = (along > 0) & (along < spec.tip_radius)
        edge_glint = np.exp(-(((across - rng.uniform(-2.5, 2.5)) / rng.uniform(1.8, 3.8)) ** 2))
        spec_map = np.clip(
            glint * rng.uniform(0.18, 0.52) + edge_glint * blade_mask * rng.uniform(0.08, 0.28),
            0.0,
            0.68,
        )[..., None]
        body = body * (1.0 - spec_map) + 255.0 * spec_map

    body = np.clip(body, 0, 255)
    if spec.shape == "half_disc_target":
        # Paint bright silver/white inductive foil over the 180-deg back semicircle of the hub
        foil_val = rng.uniform(210.0, 245.0)
        foil_rgb = np.array([foil_val, foil_val, min(252.0, foil_val + rng.uniform(-4, 6))], dtype=np.float32)
        foil_grad = 1.0 + ((dx * light_dx + dy * light_dy) / max(hr * 1.6, 1.0)).clip(-0.15, 0.15)
        foil_region = (along < hr * rng.uniform(-0.08, 0.12)) & (dist <= hr * rng.uniform(0.84, 0.96))
        body[foil_region] = np.clip(foil_rgb * foil_grad[foil_region, None], 0, 255)
    elif spec.shape == "magnet_bar":
        # Paint contrasting silver/green metallic magnet inset bar on the tail end
        if rng.random() < 0.55:
            bar_rgb = np.array([rng.uniform(130, 175), rng.uniform(195, 232), rng.uniform(135, 180)], dtype=np.float32)
        else:
            sv = rng.uniform(190.0, 235.0)
            bar_rgb = np.array([sv, sv, sv], dtype=np.float32)
        bar_region = (
            (along >= -spec.tail_radius * 0.88)
            & (along <= -spec.tail_radius * 0.18)
            & (np.abs(across) <= hr * rng.uniform(0.55, 0.88))
        )
        body[bar_region] = bar_rgb
    elif spec.shape == "bulbous_tail":
        # Brighter 3D top highlight on the bulky tail cylinder
        t_dist = np.hypot(dx + spec.tail_radius * 0.72 * ux, dy + spec.tail_radius * 0.72 * uy)
        t_glow = np.exp(-((t_dist / max(hr * 0.85, 2.0)) ** 2)) * rng.uniform(22, 48)
        body = np.clip(body + t_glow[..., None], 0, 255)

    m_alpha = (mask.astype(np.float32) / 255.0)[..., None]
    canvas = canvas * (1.0 - m_alpha) + body * m_alpha

    # 3) Pivot hardware: plain_hub, dark_cap, slotted_screw, phillips_screw, rivet, hex_nut, domed_collar
    if spec.hub_style == "plain_hub":
        if rng.random() < 0.45:
            pin_r = hr * rng.uniform(0.15, 0.28)
            pin_ring = np.exp(-(((dist - pin_r) / 1.8) ** 2))
            canvas = np.clip(canvas - pin_ring[..., None] * rng.uniform(10, 22), 0, 255)
    elif spec.hub_style == "hex_nut":
        cap_r = hr * rng.uniform(0.62, 0.88)
        rot = rng.uniform(0, math.pi / 3.0)
        hex_pts = np.array(
            [
                [round(cx + cap_r * math.cos(rot + k * math.pi / 3.0)), round(cy + cap_r * math.sin(rot + k * math.pi / 3.0))]
                for k in range(6)
            ],
            dtype=np.int32,
        )
        hex_m = np.zeros((S, S), dtype=np.uint8)
        cv2.fillPoly(hex_m, [hex_pts], 255, lineType=cv2.LINE_AA)
        is_brass = rng.random() < 0.50
        cap_col = np.array([196, 162, 86] if is_brass else [176, 182, 190], dtype=np.float32)
        lit = ((dx * light_dx + dy * light_dy) / max(cap_r, 1.0)).clip(-1.0, 1.0)
        cap_img = np.clip(cap_col + lit[..., None] * 42.0, 0, 255)
        hm_a = (hex_m.astype(np.float32) / 255.0)[..., None]
        canvas = canvas * (1.0 - hm_a) + cap_img * hm_a
        bore = np.clip((cap_r * 0.36 - dist) * 1.4 + 0.5, 0.0, 1.0)[..., None]
        canvas = canvas * (1.0 - bore) + 34.0 * bore
    elif spec.hub_style == "domed_collar":
        cap_r = hr * rng.uniform(0.60, 0.90)
        cap_mask = np.clip((cap_r - dist) * 1.2 + 0.5, 0.0, 1.0)[..., None]
        cap_col = np.array([202, 206, 212], dtype=np.float32)
        lit = ((dx * light_dx + dy * light_dy) / max(cap_r, 1.0)).clip(-1.0, 1.0)
        cap_img = np.clip(cap_col + lit[..., None] * 46.0, 0, 255)
        canvas = canvas * (1.0 - cap_mask) + cap_img * cap_mask
        inner_r = cap_r * rng.uniform(0.42, 0.56)
        inner_mask = np.clip((inner_r - dist) * 1.3 + 0.5, 0.0, 1.0)[..., None]
        canvas = canvas * (1.0 - inner_mask) + np.array([46, 48, 52], dtype=np.float32) * inner_mask
    else:
        cap_r = hr * (rng.uniform(0.45, 0.72) if spec.hub_style == "rivet" else rng.uniform(0.56, 0.92))
        cap_mask = np.clip((cap_r - dist) * 1.2 + 0.5, 0.0, 1.0)[..., None]
        if spec.hub_style in ("slotted_screw", "phillips_screw"):
            is_brass = rng.random() < 0.45
            cap_col = np.array([196, 162, 86] if is_brass else [176, 182, 190], dtype=np.float32)
        elif spec.hub_style == "rivet":
            is_brass = rng.random() < 0.35
            cap_col = np.array([192, 158, 92] if is_brass else [188, 192, 198], dtype=np.float32)
        else:  # dark_cap
            cap_col = np.array([32, 34, 38], dtype=np.float32)

        lit = ((dx * light_dx + dy * light_dy) / max(cap_r, 1.0)).clip(-1.0, 1.0)
        cap_img = np.clip(cap_col + lit[..., None] * 40.0, 0, 255)
        canvas = canvas * (1.0 - cap_mask) + cap_img * cap_mask

        if spec.hub_style == "rivet":
            # Concentric machined rim + center dimple
            rim_r = np.exp(-(((dist - cap_r * 0.85) / 1.4) ** 2))[..., None]
            dimple = np.exp(-((dist / max(cap_r * 0.28, 1.5)) ** 2))[..., None]
            canvas = np.clip(canvas - rim_r * 28.0 - dimple * 34.0, 0, 255)
        elif spec.hub_style in ("slotted_screw", "phillips_screw"):
            slot_ang = rng.uniform(0, math.pi)
            slot_img = np.zeros((S, S), dtype=np.uint8)
            angles = [slot_ang] if spec.hub_style == "slotted_screw" else [slot_ang, slot_ang + math.pi / 2]
            frac = 0.84 if spec.hub_style == "slotted_screw" else 0.68
            for sa in angles:
                sx_u, sy_u = math.cos(sa), math.sin(sa)
                p1 = (round(cx - cap_r * frac * sx_u), round(cy - cap_r * frac * sy_u))
                p2 = (round(cx + cap_r * frac * sx_u), round(cy + cap_r * frac * sy_u))
                cv2.line(slot_img, p1, p2, 255, max(2, int(cap_r * 0.20)), lineType=cv2.LINE_AA)
            slot_a = (slot_img.astype(np.float32) / 255.0)[..., None] * 0.74
            canvas = canvas * (1.0 - slot_a) + 20.0 * slot_a

    return canvas


def _apply_occlusion(
    canvas: np.ndarray,
    cx: float,
    cy: float,
    angle_deg: float,
    radius: float,
    rng: np.random.Generator,
) -> np.ndarray:
    """Partially occlude a peripheral edge/corner while keeping needle direction readable."""
    S = CANVAS_SIZE
    ux, uy = _clock_unit(angle_deg)
    best_ang = (angle_deg + rng.uniform(100, 260)) % 360.0
    ox, oy = _clock_unit(best_ang)
    mode = int(rng.integers(0, 3))
    occ_mask = np.zeros((S, S), dtype=np.uint8)
    if mode == 0:
        edge_cx = cx + ox * radius * rng.uniform(1.15, 1.46)
        edge_cy = cy + oy * radius * rng.uniform(1.15, 1.46)
        occ_r = radius * rng.uniform(0.38, 0.62)
        cv2.circle(occ_mask, (int(edge_cx), int(edge_cy)), int(occ_r), 255, -1, lineType=cv2.LINE_AA)
        occ_col = np.array([rng.uniform(28, 72)] * 3, dtype=np.float32)
    elif mode == 1:
        d = radius * rng.uniform(0.68, 0.88)
        proj = (_XX - cx) * ox + (_YY - cy) * oy
        occ_mask = (proj > d).astype(np.uint8) * 255
        occ_col = np.array([rng.uniform(28, 74)] * 3, dtype=np.float32)
    else:
        px_u, py_u = -oy, ox
        d = radius * rng.uniform(0.46, 0.76)
        p1 = (int(cx + ox * d - px_u * S), int(cy + oy * d - py_u * S))
        p2 = (int(cx + ox * d + px_u * S), int(cy + oy * d + py_u * S))
        cv2.line(occ_mask, p1, p2, 255, int(rng.uniform(5, 12)), lineType=cv2.LINE_AA)
        occ_col = np.array([rng.uniform(30, 82)] * 3, dtype=np.float32)

    tip_x = int(np.clip(cx + ux * radius * 0.75, 0, S - 1))
    tip_y = int(np.clip(cy + uy * radius * 0.75, 0, S - 1))
    if occ_mask[tip_y, tip_x] > 128:
        return canvas

    blur_k = int(rng.choice([5, 7, 11]))
    occ_a = (cv2.GaussianBlur(occ_mask, (blur_k, blur_k), 0).astype(np.float32) / 255.0)[..., None]
    grad = ((_XX - cx) * ox + (_YY - cy) * oy) / max(radius, 1.0)
    occ_shaded = np.clip(occ_col + grad[..., None] * 18.0, 14, 125)
    return canvas * (1.0 - occ_a * 0.90) + occ_shaded * (occ_a * 0.90)


def _motion_blur_kernel(length: int, angle_deg: float) -> np.ndarray:
    k = np.zeros((length, length), dtype=np.float32)
    c = (length - 1) / 2.0
    rad = math.radians(angle_deg)
    dx, dy = math.cos(rad), math.sin(rad)
    for t in np.linspace(-c, c, length * 3):
        x = round(float(c + t * dx))
        y = round(float(c + t * dy))
        if 0 <= x < length and 0 <= y < length:
            k[y, x] += 1.0
    s = k.sum()
    return k / s if s > 0 else np.ones((1, 1), dtype=np.float32)


def _apply_disturbances(
    canvas: np.ndarray,
    style: str,
    effective_style: str,
    target_deg: float,
    pivot_post: tuple[float, float],
    rng: np.random.Generator,
) -> tuple[np.ndarray, list[str]]:
    """Apply realistic optical, glass, condensation, glare, motion, low-light/IR, and noise effects."""
    S = CANVAS_SIZE
    tags: list[str] = []
    img = canvas.copy()
    p0x, p0y = pivot_post

    # Severity tier: 20% clean/light, 52% moderate, 28% heavy (stronger hard-case coverage)
    tier_r = rng.random()
    severity = "clean" if tier_r < 0.20 else ("moderate" if tier_r < 0.72 else "heavy")
    tags.append(severity)

    # 1) Housing / bezel cast shadow
    if (severity == "moderate" and rng.random() < 0.45) or (severity == "heavy" and rng.random() < 0.60):
        tags.append("shadow")
        ang = rng.uniform(0, 2 * math.pi)
        offset = rng.uniform(-0.35, 0.55) * S
        soft = rng.uniform(12.0, 62.0)
        proj = (_XX - S * 0.5) * math.cos(ang) + (_YY - S * 0.5) * math.sin(ang) - offset
        sh = 1.0 / (1.0 + np.exp(-proj / soft))
        strength = rng.uniform(0.18, 0.45) if severity == "moderate" else rng.uniform(0.28, 0.62)
        img = img * (1.0 - sh[..., None] * strength)

    # 2) Dirt, grime smudges & specks
    dirt_prob = (
        0.80
        if effective_style in ("yellowed_dirty", "rust_corroded")
        else (0.32 if severity == "moderate" else 0.50)
    )
    if severity != "clean" and rng.random() < dirt_prob:
        tags.append("dirt")
        for _ in range(int(rng.integers(1, 5))):
            mx, my = rng.uniform(0, S), rng.uniform(0, S)
            rx, ry = rng.uniform(14, 54), rng.uniform(14, 54)
            blob = np.exp(-(((_XX - mx) / rx) ** 2 + ((_YY - my) / ry) ** 2))
            dirt_col = np.array(
                [rng.uniform(38, 108), rng.uniform(32, 92), rng.uniform(22, 74)], dtype=np.float32
            )
            a = blob * rng.uniform(0.08, 0.30)
            img = img * (1.0 - a[..., None]) + dirt_col * a[..., None]
        for _ in range(int(rng.integers(4, 24))):
            sx_i, sy_i = int(rng.integers(0, S)), int(rng.integers(0, S))
            sr = int(rng.integers(1, 4))
            val = float(rng.uniform(24, 96))
            cv2.circle(img, (sx_i, sy_i), sr, (val, val, val), -1, lineType=cv2.LINE_AA)

    # 3) Water spots, dried mineral rings & translucent droplets
    water_prob = 0.92 if effective_style == "water_spotted" else (0.20 if severity == "moderate" else 0.38)
    if (effective_style == "water_spotted" or severity != "clean") and rng.random() < water_prob:
        tags.append("water_spots")
        blurred = cv2.GaussianBlur(img, (9, 9), 2.6)
        n_drops = int(rng.integers(2, 8) if effective_style == "water_spotted" else rng.integers(1, 5))
        for _ in range(n_drops):
            wx, wy = rng.uniform(S * 0.08, S * 0.92), rng.uniform(S * 0.08, S * 0.92)
            wr = rng.uniform(8, 38)
            d = np.sqrt((_XX - wx) ** 2 + (_YY - wy) ** 2)
            inner = np.clip((wr - d) / 3.5, 0.0, 1.0)[..., None]
            rim = np.exp(-(((d - wr) / rng.uniform(1.6, 3.4)) ** 2))[..., None]
            img = img * (1.0 - inner * 0.55) + blurred * (inner * 0.55)
            # Dried mineral deposit ring or bright meniscus rim
            rim_shift = rng.uniform(14, 38) if rng.random() < 0.65 else -rng.uniform(14, 30)
            img = np.clip(img + rim * rim_shift, 0, 255)

    # 4) Scratches on plastic cover glass
    if severity != "clean" and rng.random() < (0.35 if severity == "moderate" else 0.55):
        tags.append("scratches")
        scratch_layer = np.zeros((S, S), dtype=np.uint8)
        for _ in range(int(rng.integers(1, 8))):
            x1, y1 = int(rng.integers(0, S)), int(rng.integers(0, S))
            length = rng.uniform(22, 165)
            ang = rng.uniform(0, 2 * math.pi)
            x2, y2 = int(x1 + math.cos(ang) * length), int(y1 + math.sin(ang) * length)
            cv2.line(scratch_layer, (x1, y1), (x2, y2), 255, int(rng.integers(1, 3)), lineType=cv2.LINE_AA)
        s_a = (scratch_layer.astype(np.float32) / 255.0)[..., None] * rng.uniform(0.14, 0.42)
        scol = 250.0 if rng.random() < 0.72 else 42.0
        img = img * (1.0 - s_a) + scol * s_a

    # 5) Specular LED glare hotspots (BOTH symmetric AND asymmetric blown-out exposure clipping!)
    glare_prob = 0.20 if severity == "clean" else (0.52 if severity == "moderate" else 0.72)
    heavy_glare = False
    if rng.random() < glare_prob:
        glare_choices = ["asymmetric_clipped", "asymmetric_clipped", "symmetric", "window_streak"]
        if severity != "clean" and style != "ir_night_greyscale":
            glare_choices.append("magenta_washout")
        glare_mode = str(rng.choice(glare_choices))
        tags.append(f"glare_{glare_mode}")

        if glare_mode == "magenta_washout":
            # Blown-out pink/magenta-white LED glare (common on IR-cut-less ESP32-CAM modules)
            side_sign = 1.0 if rng.random() < 0.5 else -1.0
            glare_deg = (target_deg + side_sign * rng.uniform(35.0, 140.0)) % 360.0
            gux, guy = _clock_unit(glare_deg)
            g_dist = S * rng.uniform(0.18, 0.40)
            gx = float(np.clip(p0x + gux * g_dist, S * 0.04, S * 0.96))
            gy = float(np.clip(p0y + guy * g_dist, S * 0.04, S * 0.96))
            rx = rng.uniform(46, 98)
            ry = rng.uniform(38, 86)
            rot = rng.uniform(0, math.pi)
            dx_g, dy_g = _XX - gx, _YY - gy
            xr = dx_g * math.cos(rot) + dy_g * math.sin(rot)
            yr = -dx_g * math.sin(rot) + dy_g * math.cos(rot)
            spot = np.exp(-0.5 * ((xr / rx) ** 2 + (yr / ry) ** 2))
            boost = rng.uniform(165, 255)
            heavy_glare = True
            tint = np.array([1.0, rng.uniform(0.45, 0.78), rng.uniform(0.88, 1.0)], dtype=np.float32)
            img = np.clip(img + (spot * boost)[..., None] * tint, 0, 255)
        elif glare_mode == "asymmetric_clipped":
            # Model real ESP32-CAM LED glare clipping one quadrant or one side of the needle
            side_sign = 1.0 if rng.random() < 0.5 else -1.0
            glare_deg = (target_deg + side_sign * rng.uniform(22.0, 72.0)) % 360.0
            gux, guy = _clock_unit(glare_deg)
            g_dist = S * rng.uniform(0.22, 0.42)
            gx = float(np.clip(p0x + gux * g_dist, S * 0.04, S * 0.96))
            gy = float(np.clip(p0y + guy * g_dist, S * 0.04, S * 0.96))
            rx = rng.uniform(22, 68)
            ry = rng.uniform(20, 62)
            rot = rng.uniform(0, math.pi)
            dx_g, dy_g = _XX - gx, _YY - gy
            xr = dx_g * math.cos(rot) + dy_g * math.sin(rot)
            yr = -dx_g * math.sin(rot) + dy_g * math.cos(rot)
            spot = np.exp(-0.5 * ((xr / rx) ** 2 + (yr / ry) ** 2))
            boost = (
                rng.uniform(45, 90)
                if severity == "clean"
                else (rng.uniform(95, 185) if severity == "moderate" else rng.uniform(140, 240))
            )
            if boost > 135:
                heavy_glare = True
            bloom = (spot * boost)[..., None] * np.array([1.0, 0.995, 0.985], dtype=np.float32)
            img = np.clip(img + bloom, 0, 255)
        elif glare_mode == "symmetric":
            # Centered dome sheen or twin symmetrical LED reflections
            if rng.random() < 0.55:
                r_g = rng.uniform(35, 95)
                spot = np.exp(-0.5 * (((_XX - p0x) ** 2 + (_YY - p0y) ** 2) / (r_g * r_g)))
                boost = rng.uniform(35, 110) if severity != "heavy" else rng.uniform(80, 155)
                img = np.clip(img + (spot * boost)[..., None], 0, 255)
            else:
                ang_s = rng.uniform(0, math.pi)
                sep = rng.uniform(35, 78)
                for sgn in (-1.0, 1.0):
                    gx = p0x + sgn * math.cos(ang_s) * sep
                    gy = p0y + sgn * math.sin(ang_s) * sep
                    rg = rng.uniform(16, 44)
                    spot = np.exp(-0.5 * (((_XX - gx) ** 2 + (_YY - gy) ** 2) / (rg * rg)))
                    boost = rng.uniform(60, 190)
                    img = np.clip(img + (spot * boost)[..., None], 0, 255)
        else:
            # Broad diagonal window glass reflection band
            ang = rng.uniform(0, math.pi)
            off = rng.uniform(-S * 0.35, S * 0.35)
            band_w = rng.uniform(14.0, 42.0)
            d_line = (_XX - S * 0.5) * math.cos(ang) + (_YY - S * 0.5) * math.sin(ang) - off
            streak = np.exp(-0.5 * (d_line / band_w) ** 2)[..., None] * rng.uniform(0.14, 0.44)
            img = img * (1.0 - streak) + 253.0 * streak

    # 6) Condensation / frosted fog (multi-scale patchy milky veil + refraction blur + micro-beads!)
    haze_prob = 0.0 if severity == "clean" else (0.28 if severity == "moderate" else 0.56)
    heavy_fog = False
    if rng.random() < haze_prob:
        patch_lo = cv2.resize(
            rng.uniform(0.55, 1.05, (6, 6)).astype(np.float32), (S, S), interpolation=cv2.INTER_CUBIC
        )
        patch_hi = cv2.resize(
            rng.uniform(0.75, 1.15, (20, 20)).astype(np.float32), (S, S), interpolation=cv2.INTER_LINEAR
        )
        patch = np.clip(patch_lo * 0.65 + patch_hi * 0.35, 0.25, 1.05)

        if severity == "heavy" and not heavy_glare and style != "ir_night_greyscale" and rng.random() < 0.52:
            heavy_fog = True
            tags.append("condensation_heavy")
            blur_sigma = rng.uniform(1.6, 3.2)
            ksize = math.ceil(blur_sigma * 3.0) * 2 + 1
            img = cv2.GaussianBlur(img, (ksize, ksize), blur_sigma)
            # Milky condensation wash leaving ~26-48% contrast (faintly readable silhouette)
            haze_level = rng.uniform(0.42, 0.66)
            h_a = np.clip(patch * haze_level, 0.0, 0.70)[..., None]
            base_fog = rng.uniform(194, 230)
            haze_col = np.array(
                [base_fog - rng.uniform(0, 10), base_fog + rng.uniform(0, 6), base_fog + rng.uniform(-4, 8)],
                dtype=np.float32,
            )
            img = img * (1.0 - h_a) + haze_col * h_a
            if rng.random() < 0.75:
                beads = np.zeros((S, S), dtype=np.float32)
                for _ in range(int(rng.integers(15, 50))):
                    bx_i, by_i = int(rng.integers(0, S)), int(rng.integers(0, S))
                    br = int(rng.integers(2, 6))
                    cv2.circle(beads, (bx_i, by_i), br, float(rng.uniform(0.2, 0.7)), -1, lineType=cv2.LINE_AA)
                beads = cv2.GaussianBlur(beads, (5, 5), 1.2)[..., None]
                img = np.clip(img + beads * rng.uniform(14, 38), 0, 255)
        else:
            tags.append("condensation_light")
            haze_level = rng.uniform(0.12, 0.36)
            h_a = np.clip(patch * haze_level, 0.0, 0.46)[..., None]
            haze_col = np.array([rng.uniform(208, 242)] * 3, dtype=np.float32)
            img = img * (1.0 - h_a) + haze_col * h_a

    # 7) Optical defocus OR directional motion smear OR embedded-camera ISP unsharp mask
    if not heavy_fog:
        blur_r = rng.random()
        if severity != "clean" and blur_r < (0.14 if severity == "moderate" else 0.24):
            tags.append("motion_smear")
            klen = int(rng.choice([5, 7, 9, 11]))
            mk = _motion_blur_kernel(klen, float(rng.uniform(0, 180)))
            img = cv2.filter2D(img, -1, mk)
        elif blur_r < (0.32 if severity == "clean" else 0.72):
            tags.append("defocus")
            sigma = (
                rng.uniform(0.4, 1.0)
                if severity == "clean"
                else (rng.uniform(0.6, 1.8) if severity == "moderate" else rng.uniform(1.2, 2.6))
            )
            ksize = math.ceil(sigma * 3.0) * 2 + 1
            img = cv2.GaussianBlur(img, (ksize, ksize), sigma)

        # Embedded-camera ISP unsharp-mask edge sharpening halo (common on OV2640/ESP32-CAM)
        if severity != "heavy" and rng.random() < 0.35:
            tags.append("isp_sharpen")
            soft_u = cv2.GaussianBlur(img, (0, 0), rng.uniform(1.2, 2.4))
            amount = rng.uniform(0.35, 0.95)
            img = np.clip(img + amount * (img - soft_u), 0, 255)

    # 8) Vignetting (lens darkening toward corners)
    if rng.random() < (0.15 if severity == "clean" else 0.42):
        tags.append("vignetting")
        vx = S * (0.5 + rng.uniform(-0.12, 0.12))
        vy = S * (0.5 + rng.uniform(-0.12, 0.12))
        r2 = ((_XX - vx) ** 2 + (_YY - vy) ** 2) / ((S * 0.72) ** 2)
        vig_strength = rng.uniform(0.16, 0.46)
        vig = np.clip(1.0 - vig_strength * (r2**1.3), 0.38, 1.0)[..., None]
        img = img * vig

    # 9) Low-light OR exposure clipping OR IR/night-mode greyscale
    is_ir = style == "ir_night_greyscale"
    if is_ir:
        tags.append("ir_night")
        # Standard luminance (avoids washing out red needles to white) or blue-weighted dark-red IR
        if rng.random() < 0.70:
            w = np.array([0.299, 0.587, 0.114], dtype=np.float32)
        else:
            w = np.array([0.18, 0.52, 0.30], dtype=np.float32)
        gray = (img[..., 0] * w[0] + img[..., 1] * w[1] + img[..., 2] * w[2])[..., None]
        # Slight neutral / cool-IR / night-green tint
        tint_pick = int(rng.integers(0, 3))
        if tint_pick == 0:
            tint = np.array([1.0, 1.0, 1.0], dtype=np.float32)
        elif tint_pick == 1:
            tint = np.array([0.97, 0.96, 1.04], dtype=np.float32)
        else:
            tint = np.array([0.94, 1.03, 0.96], dtype=np.float32)
        img = gray * tint[None, None, :]
        # Mild contrast preservation + night-mode gamma
        mean_ir = float(img.mean())
        img = mean_ir + (img - mean_ir) * rng.uniform(0.95, 1.25)
        gamma = rng.uniform(0.88, 1.38)
        img = np.power(np.clip(img / 255.0, 0.0, 1.0), gamma) * 255.0
        img = img * rng.uniform(0.68, 1.05)
    else:
        exp_r = rng.random()
        if severity != "clean" and exp_r < 0.15:
            tags.append("low_light")
            gamma = rng.uniform(1.30, 1.95)
            img = np.power(np.clip(img / 255.0, 0.0, 1.0), gamma) * 255.0
            img = img * rng.uniform(0.45, 0.78)
        elif severity != "clean" and not heavy_glare and not heavy_fog and exp_r < 0.30:
            tags.append("exposure_clipping")
            if rng.random() < 0.65:
                img = img * rng.uniform(1.12, 1.32) + rng.uniform(6.0, 20.0)
            else:
                img = img * rng.uniform(0.82, 1.05) - rng.uniform(12.0, 32.0)
        else:
            gamma = rng.uniform(0.76, 1.32) if severity != "clean" else rng.uniform(0.92, 1.10)
            img = np.power(np.clip(img / 255.0, 0.0, 1.0), gamma) * 255.0
            contrast = rng.uniform(0.74, 1.26) if severity != "clean" else rng.uniform(0.92, 1.08)
            brightness = rng.uniform(-24.0, 24.0) if severity != "clean" else rng.uniform(-8.0, 8.0)
            mean_v = float(img.mean())
            img = mean_v + (img - mean_v) * contrast + brightness

        # Camera white-balance color cast (cool/warm/greenish LED)
        warm = rng.uniform(-0.07, 0.07)
        green_shift = rng.uniform(-0.05, 0.05)
        wb = np.array([1.0 + warm, 1.0 + green_shift, 1.0 - warm], dtype=np.float32)
        img = img * wb[None, None, :]

    # 10) Sensor shot + read + mild chroma noise
    read_std = (
        rng.uniform(1.0, 3.2)
        if severity == "clean"
        else (rng.uniform(2.5, 8.0) if severity == "moderate" else rng.uniform(5.0, 13.5))
    )
    if is_ir or "low_light" in tags:
        read_std *= rng.uniform(1.2, 1.7)
    img_clip = np.clip(img, 0, 255)
    shot_std = np.sqrt(img_clip / 255.0) * rng.uniform(1.0, 5.5)
    noise = rng.normal(0.0, 1.0, size=img.shape).astype(np.float32) * (read_std + shot_std)
    img = img_clip + noise

    return np.clip(img, 0, 255).astype(np.uint8), tags


def render_one_dial(
    step: int,
    style: str,
    rng: np.random.Generator,
    *,
    clean_test: bool = False,
) -> tuple[bytes, dict]:
    """Render one analog dial image as JPEG bytes with exact needle angle `step` (0-99)."""
    S = CANVAS_SIZE
    target_deg = (step % STEPS_PER_REV) * DEG_PER_STEP

    # For IR/night-mode greyscale, sample a random physical dial style underneath
    if style == "ir_night_greyscale":
        effective_style = str(
            rng.choice(
                [
                    "meter_cluster_teardrop",
                    "utility_plastic_mixed",
                    "enamel_classic",
                    "painted_metal",
                    "black_on_white",
                    "white_on_black",
                    "brushed_metal",
                    "ticks_only_minimal",
                ]
            )
        )
    else:
        effective_style = style

    # Dial scale, pivot offset, and off-axis tilt
    tilt_bias = (0.0, 0.0)
    if effective_style == "cropped_occluded":
        radius = S * rng.uniform(0.47, 0.62)  # frequently partly out of frame
        cx = S * (0.5 + rng.uniform(-0.15, 0.15))
        cy = S * (0.5 + rng.uniform(-0.15, 0.15))
    elif effective_style == "meter_cluster_teardrop":
        # Simulate the 4 sub-dials of one meter photographed at varied distances & off-axis angles
        radius = S * rng.uniform(0.39, 0.56)
        cx = S * (0.5 + rng.uniform(-0.11, 0.11))
        cy = S * (0.5 + rng.uniform(-0.11, 0.11))
        tilt_bias = (float(rng.uniform(-0.025, 0.025)), float(rng.uniform(-0.025, 0.025)))
    elif effective_style == "pressure_gauge":
        # One large dial that often fills the window beyond its edges
        radius = S * rng.uniform(0.40, 0.60)
        cx = S * (0.5 + rng.uniform(-0.07, 0.07))
        cy = S * (0.5 + rng.uniform(-0.07, 0.07))
    else:
        radius = S * rng.uniform(0.35, 0.54)
        cx = S * (0.5 + rng.uniform(-0.10, 0.10))
        cy = S * (0.5 + rng.uniform(-0.10, 0.10))

    if clean_test:
        rot_deg = float(rng.uniform(-8.0, 8.0))
        persp_strength = float(rng.uniform(0.0, 0.035))
        tilt_bias = (0.0, 0.0)
    else:
        rot_deg = float(rng.uniform(-12.0, 12.0))
        persp_strength = float(rng.uniform(0.0, 0.050)) if rng.random() < 0.78 else 0.0

    H = build_camera_homography(S, rot_deg, persp_strength, rng, tilt_bias=tilt_bias)

    # 1) Face, cluster context & scale
    canvas, meta = _draw_background_and_face(style, effective_style, cx, cy, radius, rng)
    canvas, scale_kind = _draw_scale_and_numerals(canvas, effective_style, cx, cy, radius, meta, rng, target_deg)

    # 2) Needle & hub with exact pre-warp angle
    spec = _choose_needle_spec(effective_style, radius, meta["dark_face"], rng)
    pre_deg = solve_prewarp_angle(H, (cx, cy), spec.tip_radius, target_deg)
    canvas = _draw_needle_and_hub(canvas, cx, cy, pre_deg, spec, meta["light_ang"], rng)

    # 3) Partial occlusion
    if not clean_test and (effective_style == "cropped_occluded" or rng.random() < 0.10):
        canvas = _apply_occlusion(canvas, cx, cy, pre_deg, radius, rng)

    # Deep-set gauges are lit from the side: grey face, low contrast
    if not clean_test and effective_style == "pressure_gauge" and rng.random() < 0.50:
        canvas = canvas * rng.uniform(0.45, 0.85) + rng.uniform(0.0, 22.0)

    # 4) Camera homography
    warped = cv2.warpPerspective(
        canvas, H, (S, S), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE
    )
    p0x, p0y = _apply_homography_pt(H, cx, cy)

    # 5) Disturbances
    if clean_test:
        final_u8 = np.clip(warped, 0, 255).astype(np.uint8)
        dist_tags = ["clean_test"]
        out_size = 128
        jpeg_q = 95
    else:
        final_u8, dist_tags = _apply_disturbances(
            warped, style, effective_style, target_deg, (p0x, p0y), rng
        )
        out_size = int(rng.choice([64, 76, 80, 82, 96, 112, 128, 160]))
        jpeg_q = int(rng.integers(32, 95))

    # 6) Downsample & JPEG encode
    resized = cv2.resize(final_u8, (out_size, out_size), interpolation=cv2.INTER_AREA)
    buf = io.BytesIO()
    Image.fromarray(resized).save(buf, format="JPEG", quality=jpeg_q, subsampling=2)

    info = {
        "step": step,
        "style": style,
        "effective_style": effective_style,
        "material": meta["material"],
        "scale_kind": scale_kind,
        "needle_shape": spec.shape,
        "hub_style": spec.hub_style,
        "target_deg": target_deg,
        "pre_deg": pre_deg,
        "rot_deg": rot_deg,
        "persp": persp_strength,
        "pivot_norm": (p0x / S, p0y / S),
        "out_size": out_size,
        "jpeg_q": jpeg_q,
        "disturbances": dist_tags,
    }
    return buf.getvalue(), info


def _build_schedule(count: int, seed: int) -> list[tuple[int, int, str, int]]:
    """Build deterministic (idx, step, style, item_seed) schedule with uniform 0..99 coverage."""
    rng = np.random.default_rng(seed)
    styles = [s for s, _ in STYLE_WEIGHTS]
    weights = np.array([w for _, w in STYLE_WEIGHTS], dtype=np.float64)
    weights /= weights.sum()

    raw_counts = weights * count
    style_counts = np.floor(raw_counts).astype(int)
    rem = count - int(style_counts.sum())
    order = np.argsort(-(raw_counts - style_counts))
    for k in order[:rem]:
        style_counts[k] += 1

    jobs: list[tuple[int, int, str, int]] = []
    idx = 0
    phase = 0
    for style, sc in zip(styles, style_counts):
        step_seq = (np.arange(sc) + phase) % STEPS_PER_REV
        phase = (phase + sc) % STEPS_PER_REV
        rng.shuffle(step_seq)
        for st in step_seq:
            item_seed = int(rng.integers(0, 2**31 - 1))
            jobs.append((idx, int(st), style, item_seed))
            idx += 1

    return jobs


def _worker_batch(args: tuple[list[tuple[int, int, str, int]], str]) -> dict[str, dict[str, int]]:
    jobs, out_dir_str = args
    out_dir = Path(out_dir_str)
    style_counts: dict[str, int] = {}
    needle_counts: dict[str, int] = {}
    hub_counts: dict[str, int] = {}
    scale_counts: dict[str, int] = {}
    dist_counts: dict[str, int] = {}

    for idx, step, style, item_seed in jobs:
        rng = np.random.default_rng(item_seed)
        jpg_bytes, info = render_one_dial(step, style, rng)
        fname = f"{step:02d}pct_{style}_{idx:06d}.jpg"
        (out_dir / fname).write_bytes(jpg_bytes)
        style_counts[style] = style_counts.get(style, 0) + 1
        ns = info["needle_shape"]
        needle_counts[ns] = needle_counts.get(ns, 0) + 1
        hs = info["hub_style"]
        hub_counts[hs] = hub_counts.get(hs, 0) + 1
        sk = info["scale_kind"]
        scale_counts[sk] = scale_counts.get(sk, 0) + 1
        for tag in info["disturbances"]:
            dist_counts[tag] = dist_counts.get(tag, 0) + 1

    return {
        "styles": style_counts,
        "needles": needle_counts,
        "hubs": hub_counts,
        "scales": scale_counts,
        "disturbances": dist_counts,
    }


def make_contact_sheet(
    out_dir: Path,
    sheet_path: Path,
    per_style: int = 8,
    thumb: int = 128,
    seed: int = 7,
) -> Path:
    """Build a style-organized contact sheet (one row per style) for human visual review."""
    rng = np.random.default_rng(seed)
    styles = [s for s, _ in STYLE_WEIGHTS]
    by_style: dict[str, list[Path]] = {s: [] for s in styles}
    for p in sorted(out_dir.glob("*.jpg")):
        stem = p.stem
        parts = stem.split("_")
        if len(parts) < 3:
            continue
        style = "_".join(parts[1:-1])
        if style in by_style:
            by_style[style].append(p)

    label_w = 190
    pad = 4
    row_h = thumb + 20
    cols = per_style
    rows = len(styles)
    sheet = Image.new(
        "RGB", (label_w + cols * (thumb + pad) + pad, rows * row_h + pad), (24, 24, 28)
    )
    draw = ImageDraw.Draw(sheet)
    font = _get_font("sans", 14, rng)
    small = _get_font("mono", 11, rng)

    for r, style in enumerate(styles):
        y0 = pad + r * row_h
        draw.text((8, y0 + thumb // 2 - 8), style, fill=(240, 240, 240), font=font)
        paths = by_style[style]
        if not paths:
            continue
        picks = rng.choice(len(paths), size=min(per_style, len(paths)), replace=False)
        for c, idx in enumerate(sorted(picks)):
            p = paths[int(idx)]
            x0 = label_w + c * (thumb + pad)
            im = Image.open(p).convert("RGB").resize((thumb, thumb), Image.Resampling.BILINEAR)
            sheet.paste(im, (x0, y0))
            step_lbl = p.stem.split("_")[0]
            draw.text((x0 + 3, y0 + thumb + 2), step_lbl, fill=(255, 225, 90), font=small)

    sheet_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(sheet_path, quality=90)
    log.info("Wrote contact sheet (%d styles x %d samples) to %s", rows, cols, sheet_path)
    return sheet_path


def generate_dataset(
    out_dir: Path,
    count: int,
    seed: int,
    workers: int,
    *,
    contact_sheet: bool = False,
) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    stale = [p for p in out_dir.glob("*.jpg") if not p.name.startswith("contact_sheet")]
    if stale:
        log.info("Removing %d stale .jpg files from %s", len(stale), out_dir)
        for p in stale:
            p.unlink()

    jobs = _build_schedule(count, seed)
    t0 = time.perf_counter()

    merged: dict[str, dict[str, int]] = {
        "styles": {},
        "needles": {},
        "hubs": {},
        "scales": {},
        "disturbances": {},
    }

    if workers <= 1:
        parts = [_worker_batch((jobs, str(out_dir)))]
    else:
        chunk_size = max(1, math.ceil(len(jobs) / (workers * 4)))
        chunks = [(jobs[i : i + chunk_size], str(out_dir)) for i in range(0, len(jobs), chunk_size)]
        with ProcessPoolExecutor(max_workers=workers) as ex:
            parts = list(ex.map(_worker_batch, chunks))

    for part in parts:
        for group, kv in part.items():
            for k, v in kv.items():
                merged[group][k] = merged[group].get(k, 0) + v

    elapsed = time.perf_counter() - t0
    step_counts = [0] * STEPS_PER_REV
    per_style_steps: dict[str, list[int]] = {s: [0] * STEPS_PER_REV for s, _ in STYLE_WEIGHTS}
    for _, st, style, _ in jobs:
        step_counts[st] += 1
        per_style_steps[style][st] += 1

    style_coverage = {
        s: {
            "count": sum(cs),
            "steps_covered": sum(1 for c in cs if c > 0),
            "min_per_step": min(cs),
            "max_per_step": max(cs),
        }
        for s, cs in per_style_steps.items()
    }

    manifest = {
        "version": 2,
        "count": count,
        "seed": seed,
        "elapsed_s": round(elapsed, 2),
        "steps_covered": sum(1 for c in step_counts if c > 0),
        "min_per_step": min(step_counts),
        "max_per_step": max(step_counts),
        "styles": merged["styles"],
        "style_coverage": style_coverage,
        "needles": merged["needles"],
        "hubs": merged["hubs"],
        "scales": merged["scales"],
        "disturbances": merged["disturbances"],
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    log.info(
        "Generated %d v2 dials in %.1fs (%.0f img/s) into %s; steps=%d (%d-%d/step)",
        count,
        elapsed,
        count / max(elapsed, 1e-6),
        out_dir,
        manifest["steps_covered"],
        manifest["min_per_step"],
        manifest["max_per_step"],
    )

    if contact_sheet:
        make_contact_sheet(out_dir, out_dir / "contact_sheet_v2.jpg")

    return manifest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=Path("../datasets/dials/generated"),
        help="output directory for v2 generated JPEG dial crops",
    )
    parser.add_argument("--count", type=int, default=120000, help="total images to generate")
    parser.add_argument("--seed", type=int, default=2026, help="deterministic PRNG seed")
    parser.add_argument("--workers", type=int, default=8, help="parallel worker processes")
    parser.add_argument("--contact-sheet", action="store_true", help="write contact_sheet_v2.jpg")
    args = parser.parse_args()
    generate_dataset(
        args.out_dir, args.count, args.seed, args.workers, contact_sheet=args.contact_sheet
    )


if __name__ == "__main__":
    main()
