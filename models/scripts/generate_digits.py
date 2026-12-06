"""Deterministic synthetic digit-wheel crop generator for water-meter OCR.

Generates 11 classes (0-9 plus N for class 10) into a flat directory whose filenames
round-trip through `common.data.digit_leading_char_label`:
- `0_...` through `9_...`: fully inside the frame and unambiguously readable (zero
  margin allowed as long as zero ink pixels are clipped).
- `N_...`: mid-turn wheels, ink clipped by any frame edge, severe motion smear,
  illegible fade/glare/defocus/occlusion, or blank/empty windows.

Covers 16 distinct industrial/meter font families across multiple weights, both light
and dark/red drum polarities, cylindrical drum curvature and lighting falloff across
the drum, perspective/rotation, bezel shadows, scale ticks, glare, dirt/water marks,
ink wear, lens blur, ISP sharpening, sensor noise, and JPEG compression.

Usage:
    .venv/bin/python scripts/generate_digits.py \
        --out ../datasets/digits/generated --per-class 4000 --n-count 6000 \
        --size 40x60 --seed 42 --workers 8 --clean
"""

from __future__ import annotations

import argparse
import os
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass
from functools import cache
from io import BytesIO
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

SS = 3  # 3x supersampling (120x180 for 40x60 native) for smooth anti-aliased rendering
GLYPH_PX = 256  # base rasterization height before scaling
DIGITS = tuple(str(i) for i in range(10))
LABELS = DIGITS + ("N",)
N_BUCKETS = ("mid_turn", "clipped", "smeared", "degraded", "blank")
N_BUCKET_SHARE = {
    "mid_turn": 0.38,
    "clipped": 0.30,
    "smeared": 0.10,
    "degraded": 0.12,
    "blank": 0.10,
}


@dataclass(frozen=True)
class FontFace:
    """One installed font variant representing a mechanical/industrial register face."""

    family: str
    variant: str
    path: str
    why: str
    weight: float = 1.0
    dilate_range: tuple[float, float] = (-0.15, 0.45)
    index: int = 0

    @property
    def name(self) -> str:
        return f"{self.family} {self.variant}"


# 16 distinct font families (34 weight/width variants), all verified unslashed zeros
# and authentic for water-meter drums, utility registers, or industrial instruments.
FONT_FACES: tuple[FontFace, ...] = (
    # --- Machine-readable OCR & 7-segment LCD meter faces ---
    FontFace(
        "OCR A",
        "Regular",
        "/usr/share/fonts/OTF/OCRA.otf",
        "ISO 1073-1 angular machine-readable register face (open 4, straight-stem 6/9, flat-top 3)",
        weight=2.0,
        dilate_range=(0.2, 0.85),
    ),
    FontFace(
        "OCR B",
        "Regular",
        "/usr/share/fonts/OTF/OCRB.otf",
        "ISO 1073-2 utility-meter and optical-reading standard face",
        weight=1.4,
        dilate_range=(0.2, 0.85),
    ),
    FontFace(
        "OCR B",
        "Slim",
        "/usr/share/fonts/OTF/OCRBS.otf",
        "narrower OCR-B cut matching tight mechanical counter wheels",
        weight=1.0,
        dilate_range=(0.2, 0.85),
    ),
    FontFace(
        "DSEG7 Classic",
        "Regular",
        "/usr/share/fonts/TTF/DSEG7Classic-Regular.ttf",
        "7-segment LCD utility-meter numerals (open 4, straight-bar 1, segmented 0/6/8/9)",
        weight=0.9,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "DSEG7 Classic",
        "Bold",
        "/usr/share/fonts/TTF/DSEG7Classic-Bold.ttf",
        "heavy 7-segment LCD meter numerals",
        weight=1.2,
        dilate_range=(-0.1, 0.35),
    ),
    FontFace(
        "DSEG7 Modern",
        "Regular",
        "/usr/share/fonts/TTF/DSEG7Modern-Regular.ttf",
        "modern sharp-corner 7-segment digital meter face",
        weight=0.8,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "DSEG7 Modern",
        "Bold",
        "/usr/share/fonts/TTF/DSEG7Modern-Bold.ttf",
        "bold modern 7-segment digital meter face",
        weight=1.1,
        dilate_range=(-0.1, 0.35),
    ),
    # --- Cockpit & instrument-dial faces ---
    FontFace(
        "B612",
        "Regular",
        "/usr/share/fonts/TTF/B612-Regular.ttf",
        "Airbus cockpit instrument face engineered for small mechanical dials",
        weight=0.9,
        dilate_range=(-0.1, 0.45),
    ),
    FontFace(
        "B612",
        "Bold",
        "/usr/share/fonts/TTF/B612-Bold.ttf",
        "heavy B612 instrument strike for high-contrast drum numerals",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "B612 Mono",
        "Bold",
        "/usr/share/fonts/TTF/B612Mono-Bold.ttf",
        "tabular instrument mono with unslashed 0 and serifed base-bar 1",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    # --- European grotesque / Helvetica clones (closest to real-this-cam) ---
    FontFace(
        "Nimbus Sans",
        "Regular",
        "/usr/share/fonts/gsfonts/NimbusSans-Regular.otf",
        "Helvetica clone; standard European utility nameplate and register grotesque",
        weight=2.0,
        dilate_range=(0.0, 0.5),
    ),
    FontFace(
        "Nimbus Sans",
        "Bold",
        "/usr/share/fonts/gsfonts/NimbusSans-Bold.otf",
        "bold Helvetica cut common on white-on-black and stamped register wheels",
        weight=1.4,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Nimbus Sans Narrow",
        "Regular",
        "/usr/share/fonts/gsfonts/NimbusSansNarrow-Regular.otf",
        "condensed Helvetica matching narrow water-meter register windows",
        weight=2.2,
        dilate_range=(0.0, 0.5),
    ),
    FontFace(
        "Nimbus Sans Narrow",
        "Bold",
        "/usr/share/fonts/gsfonts/NimbusSansNarrow-Bold.otf",
        "bold condensed Helvetica for high-fill narrow drums",
        weight=1.6,
        dilate_range=(-0.2, 0.25),
    ),
    # --- Engraved / geometric & signage faces ---
    FontFace(
        "URW Gothic",
        "Book",
        "/usr/share/fonts/gsfonts/URWGothic-Book.otf",
        "geometric engraved/milled instrument-panel numerals (Avant Garde geometry)",
        weight=0.9,
        dilate_range=(0.0, 0.55),
    ),
    FontFace(
        "URW Gothic",
        "Demi",
        "/usr/share/fonts/gsfonts/URWGothic-Demi.otf",
        "heavier geometric engraved face for molded/cast plastic drums",
        weight=1.1,
        dilate_range=(-0.15, 0.35),
    ),
    FontFace(
        "Overpass",
        "Regular",
        "/usr/share/fonts/TTF/overpass-regular.ttf",
        "Highway Gothic / DIN-adjacent industrial signage face",
        weight=0.9,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Overpass",
        "SemiBold",
        "/usr/share/fonts/TTF/overpass-semibold.ttf",
        "DIN-like engraved panel lettering with medium-heavy stroke",
        weight=1.0,
        dilate_range=(-0.15, 0.3),
    ),
    FontFace(
        "Overpass",
        "Bold",
        "/usr/share/fonts/TTF/overpass-bold.ttf",
        "bold DIN/signage stroke for dark-drum white numerals",
        weight=0.9,
        dilate_range=(-0.2, 0.25),
    ),
    # --- Industrial & technical grotesques ---
    FontFace(
        "Liberation Sans",
        "Regular",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "Arial clone ubiquitous on pad-printed industrial plates",
        weight=1.3,
        dilate_range=(0.0, 0.5),
    ),
    FontFace(
        "Liberation Sans",
        "Bold",
        "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
        "bold Arial clone for heavy-ink stamped wheels",
        weight=1.1,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Roboto",
        "Regular",
        "/usr/share/fonts/TTF/Roboto-Regular.ttf",
        "modern mechanical sans with tall straight-sided oval counters",
        weight=1.3,
        dilate_range=(0.0, 0.5),
    ),
    FontFace(
        "Roboto",
        "Bold",
        "/usr/share/fonts/TTF/Roboto-Bold.ttf",
        "bold mechanical sans for high-contrast drums",
        weight=1.1,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Roboto Condensed",
        "Regular",
        "/usr/share/fonts/TTF/RobotoCondensed-Regular.ttf",
        "condensed engineering grotesque matching tall narrow meter drums",
        weight=1.5,
        dilate_range=(0.0, 0.5),
    ),
    FontFace(
        "Roboto Condensed",
        "Bold",
        "/usr/share/fonts/TTF/RobotoCondensed-Bold.ttf",
        "bold condensed engineering grotesque",
        weight=1.3,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Fira Sans",
        "Regular",
        "/usr/share/fonts/TTF/FiraSans-Regular.ttf",
        "technical device sans with distinct open-counter geometry",
        weight=0.9,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Fira Sans",
        "Bold",
        "/usr/share/fonts/TTF/FiraSans-Bold.ttf",
        "bold technical device sans",
        weight=0.9,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Fira Sans Condensed",
        "Regular",
        "/usr/share/fonts/TTF/FiraSansCondensed-Regular.ttf",
        "condensed technical sans for narrow drum wheels",
        weight=1.0,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Fira Sans Condensed",
        "Bold",
        "/usr/share/fonts/TTF/FiraSansCondensed-Bold.ttf",
        "bold condensed technical sans",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Fira Sans Compressed",
        "Bold",
        "/usr/share/fonts/TTF/FiraSansCompressed-Bold.ttf",
        "extra-narrow technical sans matching tall slim mechanical drums",
        weight=1.0,
        dilate_range=(-0.15, 0.3),
    ),
    FontFace(
        "IBM Plex Sans",
        "Regular",
        "/usr/share/fonts/TTF/IBMPlexSans-Regular.ttf",
        "industrial grotesque with crisp squared stroke terminals",
        weight=1.1,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "IBM Plex Sans",
        "Bold",
        "/usr/share/fonts/TTF/IBMPlexSans-Bold.ttf",
        "bold squared-terminal industrial grotesque",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "IBM Plex Sans Condensed",
        "Regular",
        "/usr/share/fonts/TTF/IBMPlexSansCondensed-Regular.ttf",
        "condensed industrial Plex matching tight counter spacing",
        weight=1.1,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "IBM Plex Sans Condensed",
        "Bold",
        "/usr/share/fonts/TTF/IBMPlexSansCondensed-Bold.ttf",
        "bold condensed industrial Plex",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Inter",
        "Regular",
        "/usr/share/fonts/inter/Inter.ttc",
        "technical grotesque with short-flag 1 and clean flat-base 2",
        weight=1.1,
        dilate_range=(0.0, 0.45),
        index=0,
    ),
    FontFace(
        "Inter",
        "SemiBold",
        "/usr/share/fonts/inter/Inter.ttc",
        "medium-heavy Inter cut",
        weight=0.9,
        dilate_range=(-0.15, 0.3),
        index=12,
    ),
    FontFace(
        "Inter",
        "Bold",
        "/usr/share/fonts/inter/Inter.ttc",
        "bold Inter cut",
        weight=0.8,
        dilate_range=(-0.2, 0.25),
        index=14,
    ),
    FontFace(
        "Open Sans",
        "Regular",
        "/usr/share/fonts/TTF/OpenSans-Regular.ttf",
        "humanist grotesque widespread on utility controllers",
        weight=0.9,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Open Sans",
        "Bold",
        "/usr/share/fonts/TTF/OpenSans-Bold.ttf",
        "bold Open Sans strike",
        weight=0.9,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Source Sans 3",
        "Regular",
        "/usr/share/fonts/adobe-source-sans/SourceSans3-Regular.otf",
        "technical sans with balanced proportions",
        weight=0.9,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Source Sans 3",
        "Bold",
        "/usr/share/fonts/adobe-source-sans/SourceSans3-Bold.otf",
        "bold Source Sans 3 strike",
        weight=0.8,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "DejaVu Sans",
        "Regular",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "wide embedded-device sans for broad stamped digits",
        weight=0.8,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "DejaVu Sans",
        "Bold",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "bold wide embedded-device sans",
        weight=0.8,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "DejaVu Sans Condensed",
        "Regular",
        "/usr/share/fonts/TTF/DejaVuSansCondensed.ttf",
        "condensed embedded-device sans",
        weight=1.0,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "DejaVu Sans Condensed",
        "Bold",
        "/usr/share/fonts/TTF/DejaVuSansCondensed-Bold.ttf",
        "bold condensed embedded-device sans",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Noto Sans",
        "Regular",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "neutral utility grotesque",
        weight=1.0,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Noto Sans",
        "Bold",
        "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        "bold neutral utility grotesque",
        weight=0.9,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Noto Sans Condensed",
        "Regular",
        "/usr/share/fonts/noto/NotoSans-Condensed.ttf",
        "condensed neutral utility grotesque",
        weight=1.1,
        dilate_range=(0.0, 0.45),
    ),
    FontFace(
        "Noto Sans Condensed",
        "Bold",
        "/usr/share/fonts/noto/NotoSans-CondensedBold.ttf",
        "bold condensed utility grotesque",
        weight=1.0,
        dilate_range=(-0.2, 0.25),
    ),
    FontFace(
        "Noto Sans ExtraCondensed",
        "Bold",
        "/usr/share/fonts/noto/NotoSans-ExtraCondensedBold.ttf",
        "ultra-condensed utility grotesque for narrow counter wheels",
        weight=1.0,
        dilate_range=(-0.15, 0.3),
    ),
)


@dataclass
class RenderedSample:
    """One generated crop and its exact ground-truth geometry metadata."""

    image: np.ndarray  # uint8 HxWx3 RGB (pre-JPEG or JPEG-roundtripped)
    label: str  # '0'-'9' or 'N'
    bucket: str  # 'digit' or one of N_BUCKETS
    face: str
    family: str
    regime: str  # 'this_cam', 'light_drum', 'dark_drum', 'white_on_red', 'red_on_light'
    glyph_bbox: tuple[int, int, int, int] | None  # exact native-px ink bbox for digits
    clipped_pixels: int  # ink pixels cut off by frame boundary (must be 0 for digits)


def parse_size(text: str) -> tuple[int, int]:
    width, height = text.lower().split("x")
    return int(width), int(height)


def available_faces() -> list[FontFace]:
    return [f for f in FONT_FACES if Path(f.path).is_file()]


@cache
def _glyph_base(face: FontFace, char: str) -> np.ndarray:
    """High-res ink mask (float32 0..1), tightly cropped to ink bounds."""
    font = ImageFont.truetype(face.path, GLYPH_PX, index=face.index)
    canvas = Image.new("L", (GLYPH_PX * 2, GLYPH_PX * 2), 0)
    ImageDraw.Draw(canvas).text((GLYPH_PX // 2, GLYPH_PX // 2), char, font=font, fill=255)
    mask = np.asarray(canvas, dtype=np.float32) / 255.0
    rows = np.where(mask.max(axis=1) > 0.02)[0]
    cols = np.where(mask.max(axis=0) > 0.02)[0]
    if len(rows) == 0 or len(cols) == 0:
        raise ValueError(f"Font {face.name} rendered empty mask for {char!r}")
    return mask[rows[0] : rows[-1] + 1, cols[0] : cols[-1] + 1].copy()


@cache
def _face_zero_aspect(face: FontFace) -> float:
    m = _glyph_base(face, "0")
    return float(m.shape[1]) / float(m.shape[0])


def _perspective_coeffs(
    src_pts: list[tuple[float, float]], dst_pts: list[tuple[float, float]]
) -> tuple[float, ...]:
    """Solve 8-DOF homography mapping output coords (dst) -> input coords (src) for PIL."""
    matrix = []
    rhs = []
    for (sx, sy), (dx, dy) in zip(src_pts, dst_pts, strict=True):
        matrix.append([dx, dy, 1.0, 0.0, 0.0, 0.0, -sx * dx, -sx * dy])
        rhs.append(sx)
        matrix.append([0.0, 0.0, 0.0, dx, dy, 1.0, -sy * dx, -sy * dy])
        rhs.append(sy)
    res = np.linalg.solve(np.array(matrix, dtype=np.float64), np.array(rhs, dtype=np.float64))
    return tuple(float(v) for v in res)


def _apply_perspective(pil_mask: Image.Image, rng: np.random.Generator, strength: float) -> Image.Image:
    """Apply subtle 3D tilt/perspective warp with generous padding so nothing clips."""
    if strength <= 0.002:
        return pil_mask
    w, h = pil_mask.size
    pad = max(6, round(max(w, h) * 0.14))
    padded = Image.new("L", (w + 2 * pad, h + 2 * pad), 0)
    padded.paste(pil_mask, (pad, pad))
    pw, ph = padded.size
    dx_max = w * strength
    dy_max = h * strength
    # Keystone / tilt perturbation at the four corners
    src = [(0.0, 0.0), (pw, 0.0), (pw, ph), (0.0, ph)]
    dst = [
        (rng.uniform(-dx_max, dx_max), rng.uniform(-dy_max, dy_max)),
        (pw + rng.uniform(-dx_max, dx_max), rng.uniform(-dy_max, dy_max)),
        (pw + rng.uniform(-dx_max, dx_max), ph + rng.uniform(-dy_max, dy_max)),
        (rng.uniform(-dx_max, dx_max), ph + rng.uniform(-dy_max, dy_max)),
    ]
    coeffs = _perspective_coeffs(src, dst)
    return padded.transform((pw, ph), Image.Transform.PERSPECTIVE, coeffs, resample=Image.BICUBIC)


def _drum_curvature_warp(mask: np.ndarray, h_curve: float, v_foreshorten: float) -> np.ndarray:
    """Cylindrical drum geometry: slight horizontal bow + vertical cylinder foreshortening."""
    if abs(h_curve) < 0.003 and abs(v_foreshorten) < 0.01:
        return mask
    h, w = mask.shape
    ys = (np.arange(h, dtype=np.float32) - (h - 1) * 0.5) / max(1.0, h * 0.5)
    # Vertical cylindrical foreshortening: arcsin projection compresses strokes near top/bottom
    if v_foreshorten >= 0.01:
        k = float(np.clip(v_foreshorten, 0.01, 0.65))
        y_mapped = np.arcsin(np.clip(ys * k, -0.999, 0.999)) / np.arcsin(k)
        src_y = (y_mapped * 0.5 + 0.5) * (h - 1)
    else:
        src_y = np.arange(h, dtype=np.float32)

    # Horizontal subtle bow towards top/bottom of cylinder
    shrink = 1.0 + h_curve * (ys**2)
    xs = np.arange(w, dtype=np.float32)
    cx = (w - 1) * 0.5
    src_x = cx + (xs[None, :] - cx) / shrink[:, None]

    # Bilinear sample
    y0 = np.clip(np.floor(src_y), 0, h - 1).astype(np.int32)
    y1 = np.clip(y0 + 1, 0, h - 1)
    fy = np.clip(src_y - y0, 0.0, 1.0)[:, None]

    x0 = np.clip(np.floor(src_x), 0, w - 1).astype(np.int32)
    x1 = np.clip(x0 + 1, 0, w - 1)
    fx = np.clip(src_x - x0, 0.0, 1.0)

    top = mask[y0[:, None], x0] * (1.0 - fx) + mask[y0[:, None], x1] * fx
    bot = mask[y1[:, None], x0] * (1.0 - fx) + mask[y1[:, None], x1] * fx
    return top * (1.0 - fy) + bot * fy


def _tight_crop_mask(mask: np.ndarray, threshold: float = 0.04) -> np.ndarray:
    rows = np.where(mask.max(axis=1) > threshold)[0]
    cols = np.where(mask.max(axis=0) > threshold)[0]
    if len(rows) == 0 or len(cols) == 0:
        return mask
    return mask[rows[0] : rows[-1] + 1, cols[0] : cols[-1] + 1]


@cache
def _mechanical_variant_base(char: str, stroke_ratio: float = 0.17, variant: int = 0) -> np.ndarray:
    """Procedural mechanical-drum glyph variants absent from standard Latin sans fonts:
    flagless vertical-bar '1', open-top '4', and boxy straight-stem '6' and '9'.
    """
    h = GLYPH_PX
    w = round(h * 0.58)
    sw = max(8, round(h * stroke_ratio))
    img = Image.new("L", (w, h), 0)
    draw = ImageDraw.Draw(img)

    if char == "1":
        bw = max(sw, round(w * 0.32))
        x0 = (w - bw) // 2
        draw.rounded_rectangle([x0, 0, x0 + bw - 1, h - 1], radius=bw // 4, fill=255)
    elif char == "4":
        bar_y = round(h * 0.58)
        draw.rectangle([0, 0, sw - 1, bar_y + sw // 2], fill=255)
        draw.rectangle([0, bar_y - sw // 2, w - 1, bar_y + sw // 2], fill=255)
        rx = round(w * 0.70)
        draw.rectangle([rx - sw // 2, 0, rx + sw // 2, h - 1], fill=255)
    elif char == "6":
        r = sw
        draw.rounded_rectangle([0, 0, sw - 1, h - 1], radius=sw // 3, fill=255)
        if variant == 0:
            # Short top horizontal lip (OCR-A / mechanical drum style)
            draw.rounded_rectangle([0, 0, round(w * 0.54), sw - 1], radius=sw // 3, fill=255)
            top_loop = round(h * 0.42)
        else:
            # Pure straight-stem / tall-loop drum 6 (minimal top curve, b-like silhouette)
            top_loop = round(h * 0.36)
        draw.rounded_rectangle([0, top_loop, w - 1, h - 1], radius=r, fill=255)
        draw.rounded_rectangle(
            [sw, top_loop + sw, w - 1 - sw, h - 1 - sw], radius=max(4, r // 2), fill=0
        )
    elif char == "9":
        base6 = _mechanical_variant_base("6", stroke_ratio, variant)
        return np.rot90(base6, 2).copy()
    else:
        raise ValueError(f"no mechanical variant for {char!r}")

    mask = np.asarray(img, dtype=np.float32) / 255.0
    return _tight_crop_mask(mask, threshold=0.02).copy()


def _render_warped_glyph(
    face: FontFace,
    char: str,
    target_h_ss: float,
    condense: float,
    dilate_native_px: float,
    angle_deg: float,
    perspective: float,
    h_curve: float,
    v_foreshorten: float,
    stencil_gap: bool,
    rng: np.random.Generator,
    use_mech_variant: bool = False,
) -> np.ndarray:
    """Render one glyph at supersampled resolution, warped and tightly cropped to ink."""
    if use_mech_variant and char in ("1", "4", "6", "9"):
        sr = float(rng.choice((0.14, 0.17, 0.20)))
        var = int(rng.integers(0, 2))
        base = _mechanical_variant_base(char, sr, var)
    else:
        base = _glyph_base(face, char)
    aspect = base.shape[1] / base.shape[0]
    h = max(10, round(target_h_ss))
    w = max(6, round(h * aspect * condense))
    pad = max(6, round(abs(dilate_native_px) * SS) + 4)

    pil = Image.fromarray((base * 255.0).astype(np.uint8)).resize((w, h), Image.LANCZOS)
    padded = Image.new("L", (w + 2 * pad, h + 2 * pad), 0)
    padded.paste(pil, (pad, pad))

    if dilate_native_px > 0.06:
        r = max(1, round(dilate_native_px * SS))
        padded = padded.filter(ImageFilter.MaxFilter(2 * r + 1))
    elif dilate_native_px < -0.06:
        r = max(1, round(-dilate_native_px * SS))
        eroded = padded.filter(ImageFilter.MinFilter(2 * r + 1))
        # Guard against eroding thin strokes away completely
        if np.asarray(eroded).mean() > 0.35 * np.asarray(padded).mean():
            padded = eroded

    if abs(angle_deg) > 0.05:
        padded = padded.rotate(angle_deg, resample=Image.BICUBIC, expand=True, fillcolor=0)

    if perspective > 0.002:
        padded = _apply_perspective(padded, rng, perspective)

    mask = np.asarray(padded, dtype=np.float32) / 255.0
    mask = _tight_crop_mask(mask, threshold=0.04)

    if stencil_gap and mask.shape[0] > 18 and mask.shape[1] > 10:
        # Subtle mechanical stencil / engraved hairline gap that never breaks legibility
        gap_w = max(1, round(rng.uniform(0.5, 1.1) * SS))
        if rng.random() < 0.6:
            gy = int(rng.uniform(0.38, 0.62) * mask.shape[0])
            mask[max(0, gy - gap_w // 2) : min(mask.shape[0], gy + (gap_w + 1) // 2), :] *= rng.uniform(
                0.05, 0.25
            )
        else:
            gx = int(rng.uniform(0.42, 0.58) * mask.shape[1])
            mask[:, max(0, gx - gap_w // 2) : min(mask.shape[1], gx + (gap_w + 1) // 2)] *= rng.uniform(
                0.05, 0.25
            )

    mask = _drum_curvature_warp(mask, h_curve, v_foreshorten)
    return _tight_crop_mask(mask, threshold=0.04)


def _smooth_noise(shape: tuple[int, int], cell: int, rng: np.random.Generator) -> np.ndarray:
    """Smooth low-frequency 0..1 field for lighting mottle, wear, dirt and shadows."""
    h, w = shape
    gh = max(2, h // cell)
    gw = max(2, w // cell)
    coarse = rng.random((gh, gw)).astype(np.float32)
    up = Image.fromarray((coarse * 255.0).astype(np.uint8)).resize((w, h), Image.BICUBIC)
    return np.clip(np.asarray(up, dtype=np.float32) / 255.0, 0.0, 1.0)


def _realistic_cast(rng: np.random.Generator, temp_scale: float = 10.0) -> np.ndarray:
    """Realistic camera AWB / yellowed-plastic color cast (warm-cool + mild green)."""
    warm = rng.uniform(-temp_scale, temp_scale)
    green = rng.uniform(-temp_scale * 0.25, temp_scale * 0.35)
    return np.array([warm, green, -warm], dtype=np.float32)


def _sample_palette(rng: np.random.Generator) -> tuple[str, np.ndarray, np.ndarray]:
    """Sample (regime, drum_rgb, ink_rgb) covering this-cam and diverse real water meters."""
    u = rng.random()
    if u < 0.30:
        # Cool light gray/white drum with dark gray ink — matches real-this-cam closely
        regime = "this_cam"
        g = rng.uniform(162.0, 194.0)
        cool = rng.uniform(4.0, 12.0)
        bg = np.array([g - cool, g, g + rng.uniform(-1.5, 2.5)], dtype=np.float32)
        bg += rng.normal(0.0, 2.0, 3).astype(np.float32)
        delta = rng.uniform(58.0, 94.0)
        ink = bg - delta * np.array([1.00, 0.97, 0.94], dtype=np.float32)
        ink += rng.normal(0.0, 2.0, 3).astype(np.float32)
    elif u < 0.56:
        # General light drum (white, warm cream, light gray, yellowed plastic, dim/hazy gray)
        regime = "light_drum"
        g = rng.uniform(118.0, 240.0)
        bg = np.clip(g + _realistic_cast(rng, 14.0), 108.0, 248.0)
        if rng.random() < 0.22:
            delta = rng.uniform(24.0, 55.0)
        else:
            delta = rng.uniform(55.0, min(195.0, g - 12.0))
        ink = np.clip(bg - delta + _realistic_cast(rng, 6.0), 8.0, bg - 22.0)
    elif u < 0.86:
        # Dark drum (black, charcoal, dark slate, dim gray-brown) with white/light-gray ink
        regime = "dark_drum"
        g = rng.uniform(22.0, 110.0)
        bg = np.clip(g + _realistic_cast(rng, 10.0), 12.0, 118.0)
        if rng.random() < 0.22:
            delta = rng.uniform(26.0, 62.0)
        else:
            delta = rng.uniform(62.0, min(205.0, 246.0 - g))
        ink = np.clip(bg + delta + _realistic_cast(rng, 8.0), bg + 24.0, 250.0)
    elif u < 0.94:
        # Red fractional wheel with white/cream ink
        regime = "white_on_red"
        r = rng.uniform(122.0, 205.0)
        gb = rng.uniform(32.0, 90.0)
        bg = np.array([r, gb + rng.uniform(-5, 5), gb + rng.uniform(-6, 5)], dtype=np.float32)
        ink_g = rng.uniform(194.0, 246.0)
        ink = np.clip(ink_g + _realistic_cast(rng, 6.0), 182.0, 252.0)
    else:
        # Red/burgundy ink on light white/cream/gray drum
        regime = "red_on_light"
        g = rng.uniform(168.0, 238.0)
        bg = np.clip(g + _realistic_cast(rng, 9.0), 155.0, 248.0)
        ink = np.array(
            [rng.uniform(128.0, 198.0), rng.uniform(35.0, 84.0), rng.uniform(35.0, 86.0)],
            dtype=np.float32,
        )
    return regime, np.clip(bg, 0.0, 255.0), np.clip(ink, 0.0, 255.0)


def _drum_shading(
    h_ss: int, w_ss: int, regime: str, rng: np.random.Generator
) -> tuple[np.ndarray, np.ndarray]:
    """Cylindrical drum lighting field (multiplicative) and optional specular highlight (additive).

    Lighting falls off across the cylindrical drum surface (vertical curvature) rather than
    radially from the frame centre, plus subtle window/bezel edge shadows.
    """
    ys = np.linspace(-1.0, 1.0, h_ss, dtype=np.float32)[:, None]
    xs = np.linspace(-1.0, 1.0, w_ss, dtype=np.float32)[None, :]

    # Cylinder normal angle theta(y) across the exposed arc of the drum
    if regime == "this_cam":
        arc = rng.uniform(0.32, 0.58)  # subtle curvature matching real-this-cam
        light_el = rng.uniform(-0.22, 0.22)
    else:
        arc = rng.uniform(0.35, 0.95)
        light_el = rng.uniform(-0.55, 0.55)

    theta = ys * arc
    # Lambertian cosine falloff across the cylinder + ambient fill
    ambient = rng.uniform(0.45, 0.78) if regime != "this_cam" else rng.uniform(0.76, 0.92)
    lambert = np.cos(theta - light_el)
    cyl = ambient + (1.0 - ambient) * np.clip(lambert, 0.0, 1.0)
    # Normalize so mean illumination stays near 1.0
    cyl /= max(0.2, float(cyl.mean()))

    # Slight horizontal illumination tilt & low-frequency surface mottling
    h_tilt = 1.0 + rng.uniform(-0.08, 0.08) * xs
    mottle_amp = 0.03 if regime == "this_cam" else rng.uniform(0.03, 0.10)
    mottle = 1.0 + (_smooth_noise((h_ss, w_ss), max(8, h_ss // 7), rng) - 0.5) * mottle_amp

    # Window / bezel shadows (real-this-cam always has a 1-3 px dark strip on the left)
    px_x = np.arange(w_ss, dtype=np.float32) / SS
    px_y = np.arange(h_ss, dtype=np.float32) / SS
    w_nat = w_ss / SS
    h_nat = h_ss / SS
    bezel = np.ones((h_ss, w_ss), dtype=np.float32)

    if regime == "this_cam":
        left_depth = rng.uniform(0.14, 0.25)
        left_decay = rng.uniform(1.1, 1.9)
        bezel *= (1.0 - left_depth * np.exp(-px_x / left_decay))[None, :]
        if rng.random() < 0.35:
            bezel *= (1.0 - rng.uniform(0.03, 0.08) * np.exp(-(w_nat - 1.0 - px_x) / 1.4))[None, :]
    else:
        # Left/right/top/bottom bezel shadows with varied strengths
        if rng.random() < 0.65:
            bezel *= (1.0 - rng.uniform(0.10, 0.42) * np.exp(-px_x / rng.uniform(1.0, 3.0)))[None, :]
        if rng.random() < 0.55:
            bezel *= (
                1.0 - rng.uniform(0.10, 0.42) * np.exp(-(w_nat - 1.0 - px_x) / rng.uniform(1.0, 3.0))
            )[None, :]
        if rng.random() < 0.45:
            bezel *= (1.0 - rng.uniform(0.08, 0.35) * np.exp(-px_y / rng.uniform(1.0, 3.5)))[:, None]
        if rng.random() < 0.45:
            bezel *= (
                1.0 - rng.uniform(0.08, 0.35) * np.exp(-(h_nat - 1.0 - px_y) / rng.uniform(1.0, 3.5))
            )[:, None]

    # Occasional soft directional cast shadow across part of the crop
    if rng.random() < (0.15 if regime == "this_cam" else 0.35):
        ang = rng.uniform(0.0, 2.0 * np.pi)
        proj = xs * np.cos(ang) + ys * np.sin(ang)
        offset = rng.uniform(-0.3, 0.6)
        softness = rng.uniform(0.25, 0.8)
        shadow_mask = 1.0 / (1.0 + np.exp(-(proj - offset) / softness))
        shadow_strength = rng.uniform(0.06, 0.22) if regime == "this_cam" else rng.uniform(0.10, 0.34)
        bezel *= 1.0 - shadow_strength * shadow_mask

    mult = np.clip(cyl * h_tilt * mottle * bezel, 0.35, 1.35)

    # Optional cylindrical specular band / plastic cover glare (mild for digits)
    spec = np.zeros((h_ss, w_ss), dtype=np.float32)
    glare_prob = 0.18 if regime == "this_cam" else 0.40
    if rng.random() < glare_prob:
        if rng.random() < 0.6:
            # Horizontal glossy drum reflection band
            band_y = rng.uniform(-0.75, 0.75)
            band_w = rng.uniform(0.12, 0.38)
            band = np.exp(-0.5 * ((ys - band_y) / band_w) ** 2)
            # Modulate horizontally so it looks natural
            band = band * (0.65 + 0.35 * np.exp(-0.5 * ((xs - rng.uniform(-0.5, 0.5)) / 0.7) ** 2))
            amp = rng.uniform(8.0, 26.0) if regime == "this_cam" else rng.uniform(12.0, 52.0)
            spec += amp * band
        else:
            # Soft elliptical LED reflection spot on the transparent cover
            gx = rng.uniform(-0.7, 0.7)
            gy = rng.uniform(-0.7, 0.7)
            rx = rng.uniform(0.22, 0.65)
            ry = rng.uniform(0.18, 0.55)
            spot = np.exp(-0.5 * (((xs - gx) / rx) ** 2 + ((ys - gy) / ry) ** 2))
            amp = rng.uniform(10.0, 28.0) if regime == "this_cam" else rng.uniform(15.0, 58.0)
            spec += amp * spot

    return mult, spec


def _add_drum_ticks_and_bezel_frame(
    img: np.ndarray,
    ink_rgb: np.ndarray,
    regime: str,
    rng: np.random.Generator,
    is_mid_turn: bool,
) -> None:
    """Optionally paint realistic sub-graduation ticks on drum margin or housing rim."""
    h_ss, w_ss, _ = img.shape
    # Sub-unit ticks along right or left edge (fractional wheels)
    if regime != "this_cam" and rng.random() < 0.16:
        side_right = rng.random() < 0.75
        tick_len = round(rng.uniform(1.8, 3.8) * SS)
        tick_thick = max(1, round(rng.uniform(0.6, 1.1) * SS))
        spacing = round(rng.uniform(5.5, 9.0) * SS)
        y0 = int(rng.integers(0, spacing))
        alpha = rng.uniform(0.45, 0.85)
        for ty in range(y0, h_ss, spacing):
            y1 = min(h_ss, ty + tick_thick)
            if side_right:
                img[ty:y1, w_ss - tick_len :] = (
                    img[ty:y1, w_ss - tick_len :] * (1.0 - alpha) + ink_rgb * alpha
                )
            else:
                img[ty:y1, :tick_len] = img[ty:y1, :tick_len] * (1.0 - alpha) + ink_rgb * alpha

    # Colored/dark housing bezel frame (single-side, dual-vertical wheel seams, or 4-sided
    # recessed window box). Teaches the classifier to ignore housing borders around narrow
    # digits like '1' and '7' instead of confusing a rectangular frame with '0'.
    if regime != "this_cam" and rng.random() < 0.26:
        mode = rng.random()
        if rng.random() < 0.35:
            frame_rgb = np.array(
                [rng.uniform(140, 205), rng.uniform(40, 82), rng.uniform(35, 75)], dtype=np.float32
            )
        elif rng.random() < 0.70:
            g = rng.uniform(20, 80)
            frame_rgb = np.array([g, g, g], dtype=np.float32)
        else:
            g = rng.uniform(165, 225)
            frame_rgb = np.array([g, g, g], dtype=np.float32)
        alpha = rng.uniform(0.55, 0.90)
        if mode < 0.45:
            # Dual vertical wheel-gap seams on left and right edges
            bw_l = max(1, round(rng.uniform(1.0, 3.2) * SS))
            bw_r = max(1, round(rng.uniform(1.0, 3.2) * SS))
            img[:, :bw_l] = img[:, :bw_l] * (1.0 - alpha) + frame_rgb * alpha
            img[:, -bw_r:] = img[:, -bw_r:] * (1.0 - alpha) + frame_rgb * alpha
        elif mode < 0.80:
            # Full 4-sided recessed meter window frame
            bw_x = max(1, round(rng.uniform(1.2, 3.2) * SS))
            bw_y = max(1, round(rng.uniform(1.2, 3.5) * SS))
            img[:, :bw_x] = img[:, :bw_x] * (1.0 - alpha) + frame_rgb * alpha
            img[:, -bw_x:] = img[:, -bw_x:] * (1.0 - alpha) + frame_rgb * alpha
            img[:bw_y, :] = img[:bw_y, :] * (1.0 - alpha) + frame_rgb * alpha
            img[-bw_y:, :] = img[-bw_y:, :] * (1.0 - alpha) + frame_rgb * alpha
        else:
            # Single-edge housing sliver (top, bottom, left, or right)
            bw = max(1, round(rng.uniform(1.0, 2.8) * SS))
            side = int(rng.integers(0, 4))
            if side == 0:
                img[:, :bw] = img[:, :bw] * (1.0 - alpha) + frame_rgb * alpha
            elif side == 1:
                img[:, -bw:] = img[:, -bw:] * (1.0 - alpha) + frame_rgb * alpha
            elif side == 2:
                img[:bw, :] = img[:bw, :] * (1.0 - alpha) + frame_rgb * alpha
            else:
                img[-bw:, :] = img[-bw:, :] * (1.0 - alpha) + frame_rgb * alpha

    # Mid-turn drum notch / horizontal seam shadow (seen in real-this-cam N crops!)
    if is_mid_turn and rng.random() < 0.45:
        seam_y = int(rng.uniform(0.25, 0.75) * h_ss)
        notch_h = max(2, round(rng.uniform(3.0, 7.0) * SS))
        notch_w = max(3, round(rng.uniform(4.0, 12.0) * SS))
        y0 = max(0, seam_y - notch_h // 2)
        y1 = min(h_ss, y0 + notch_h)
        if rng.random() < 0.7:
            img[y0:y1, :notch_w] *= rng.uniform(0.58, 0.80)
        else:
            img[y0 : min(h_ss, y0 + max(1, SS)), :] *= rng.uniform(0.70, 0.88)


def _add_dirt_and_watermarks(
    img: np.ndarray, rng: np.random.Generator, mild: bool
) -> np.ndarray:
    """Add realistic dust specks, smudges, faint water-drop rings, or hairline scratches."""
    h, w, _ = img.shape
    ys = np.arange(h, dtype=np.float32)[:, None]
    xs = np.arange(w, dtype=np.float32)[None, :]

    # Dust specks
    if rng.random() < (0.35 if mild else 0.6):
        n_specks = int(rng.integers(1, 5 if mild else 12))
        for _ in range(n_specks):
            cx = rng.uniform(0, w)
            cy = rng.uniform(0, h)
            rad = rng.uniform(0.5, 1.5 if mild else 2.8)
            d2 = (xs - cx) ** 2 + (ys - cy) ** 2
            spot = np.exp(-0.5 * d2 / (rad**2))
            delta = rng.uniform(-45.0, -12.0) if rng.random() < 0.7 else rng.uniform(12.0, 40.0)
            img = img + (delta * spot)[:, :, None]

    # Water drop / condensation ring or grime blotch
    if rng.random() < (0.20 if mild else 0.55):
        cx = rng.uniform(0.15 * w, 0.85 * w)
        cy = rng.uniform(0.15 * h, 0.85 * h)
        rad = rng.uniform(4.0, 11.0 if mild else 16.0)
        dist = np.hypot(xs - cx, ys - cy)
        ring = np.exp(-0.5 * ((dist - rad) / rng.uniform(0.9, 2.0)) ** 2)
        interior = np.clip(1.0 - dist / max(rad, 1.0), 0.0, 1.0)
        opacity = rng.uniform(0.06, 0.16) if mild else rng.uniform(0.25, 0.55)
        # Water mark slightly lifts or darkens ring and hazes interior
        mean_val = float(img.mean())
        img = img * (1.0 - opacity * 0.5 * interior[:, :, None]) + mean_val * (
            opacity * 0.5 * interior[:, :, None]
        )
        ring_sign = -1.0 if mean_val > 110.0 else 1.0
        img = img + (ring_sign * rng.uniform(10.0, 28.0 if mild else 55.0) * ring)[:, :, None]

    # Occasional fine cover scratch
    if rng.random() < (0.12 if mild else 0.30):
        x0, y0 = rng.uniform(0, w), rng.uniform(0, h)
        ang = rng.uniform(0, np.pi)
        dist_line = np.abs((xs - x0) * np.sin(ang) - (ys - y0) * np.cos(ang))
        scratch = np.exp(-0.5 * (dist_line / rng.uniform(0.35, 0.65)) ** 2)
        amp = rng.uniform(10.0, 26.0) if mild else rng.uniform(25.0, 60.0)
        img = img + (amp * scratch)[:, :, None]

    return img


def _paste_count_clipped(
    canvas: np.ndarray, mask: np.ndarray, x0: int, y0: int
) -> int:
    """Paste mask at integer top-left (x0, y0) in canvas coords; return count of clipped ink pixels."""
    mh, mw = mask.shape
    ch, cw = canvas.shape
    x1, y1 = x0 + mw, y0 + mh
    sx0, sy0 = max(0, x0), max(0, y0)
    sx1, sy1 = min(cw, x1), min(ch, y1)

    ink_total = int((mask > 0.15).sum())
    if sx1 <= sx0 or sy1 <= sy0:
        return ink_total

    patch = mask[sy0 - y0 : sy1 - y0, sx0 - x0 : sx1 - x0]
    ink_inside = int((patch > 0.15).sum())
    target = canvas[sy0:sy1, sx0:sx1]
    np.maximum(target, patch, out=target)
    return ink_total - ink_inside


def _motion_smear_vertical(array: np.ndarray, length_px: float) -> np.ndarray:
    """Vertical box-filter motion smear along the drum's rotation axis."""
    length = max(2, round(length_px))
    h = array.shape[0]
    pad_top = length // 2
    pad_bot = length - 1 - pad_top
    padded = np.pad(array, ((pad_top, pad_bot), (0, 0), (0, 0)), mode="edge")
    out = np.zeros_like(array)
    inv = 1.0 / length
    for i in range(length):
        out += padded[i : i + h] * inv
    return out


def _pick_face(faces: list[FontFace], weights: np.ndarray, rng: np.random.Generator) -> FontFace:
    return faces[int(rng.choice(len(faces), p=weights))]


def render_sample(
    label: str,
    bucket: str,
    faces: list[FontFace],
    weights: np.ndarray,
    rng: np.random.Generator,
    width: int,
    height: int,
    jpeg_roundtrip: bool = False,
) -> RenderedSample:
    """Render one synthetic water-meter digit crop strictly obeying the label rule."""
    face = _pick_face(faces, weights, rng)
    regime, bg_rgb, ink_rgb = _sample_palette(rng)
    h_ss, w_ss = height * SS, width * SS
    canvas = np.zeros((h_ss, w_ss), dtype=np.float32)

    zero_aspect = _face_zero_aspect(face)
    bbox_native: tuple[int, int, int, int] | None = None
    clipped_pixels = 0
    smear_px = 0.0
    extra_blur = 0.0
    blinding_glare = False
    heavy_dirt = False

    if label in DIGITS:
        # --- Strict 0-9 digit generation: 100% of ink inside frame, unambiguously readable ---
        if regime == "this_cam":
            target_h_frac = rng.uniform(0.76, 0.92)
            target_zero_asp = rng.uniform(0.53, 0.63)
            angle = rng.uniform(-3.0, 3.0)
            perspective = rng.uniform(0.0, 0.025) if rng.random() < 0.4 else 0.0
            h_curve = rng.uniform(0.0, 0.025)
            v_fore = rng.uniform(0.05, 0.22)
        else:
            target_h_frac = rng.uniform(0.66, 0.95)
            target_zero_asp = rng.uniform(0.48, 0.72)
            angle = rng.uniform(-5.5, 5.5)
            perspective = rng.uniform(0.0, 0.045) if rng.random() < 0.55 else 0.0
            h_curve = rng.uniform(-0.01, 0.035)
            v_fore = rng.uniform(0.05, 0.35)

        condense = float(np.clip(target_zero_asp / zero_aspect, 0.65, 1.18)) * rng.uniform(0.92, 1.06)
        dilate = rng.uniform(*face.dilate_range)
        stencil = (regime != "this_cam") and (rng.random() < 0.05)
        use_mech = (label in ("1", "4", "6", "9")) and (rng.random() < 0.16)

        mask = _render_warped_glyph(
            face,
            label,
            target_h_frac * h_ss,
            condense,
            dilate,
            angle,
            perspective,
            h_curve,
            v_fore,
            stencil,
            rng,
            use_mech_variant=use_mech,
        )

        # If rotation/perspective made the warped ink box exceed the frame, shrink proportionally
        mh, mw = mask.shape
        max_h = h_ss if rng.random() < 0.18 else max(10, h_ss - 2 * SS)
        max_w = w_ss if rng.random() < 0.18 else max(6, w_ss - 2 * SS)
        scale = min(1.0, max_h / mh, max_w / mw)
        if scale < 0.999:
            nh = max(8, int(np.floor(mh * scale)))
            nw = max(4, int(np.floor(mw * scale)))
            pil_m = Image.fromarray((mask * 255.0).astype(np.uint8)).resize((nw, nh), Image.LANCZOS)
            mask = _tight_crop_mask(np.asarray(pil_m, dtype=np.float32) / 255.0, threshold=0.04)
            mh, mw = mask.shape

        # Placement: zero margin allowed (edge-touching) while strictly keeping 0 clipped pixels
        slack_x = w_ss - mw
        slack_y = h_ss - mh
        if slack_x < 0 or slack_y < 0:
            raise AssertionError(f"Glyph {label} ({mw}x{mh}) still exceeds frame ({w_ss}x{h_ss})")

        if rng.random() < 0.15:
            # Deliberately touch one edge with zero margin (still 100% inside!)
            edge = int(rng.integers(0, 4))
            x0 = int(rng.integers(0, slack_x + 1)) if slack_x > 0 else 0
            y0 = int(rng.integers(0, slack_y + 1)) if slack_y > 0 else 0
            if edge == 0:
                x0 = 0
            elif edge == 1:
                x0 = slack_x
            elif edge == 2:
                y0 = 0
            else:
                y0 = slack_y
        elif regime == "this_cam":
            # Real-this-cam framing: roughly centered horizontally, biased slightly upward
            cx_target = slack_x * 0.5 + rng.uniform(-1.5, 2.0) * SS
            cy_target = slack_y * rng.uniform(0.15, 0.55)
            x0 = int(np.clip(round(cx_target), 0, slack_x))
            y0 = int(np.clip(round(cy_target), 0, slack_y))
        else:
            # Normal distribution around center covering full valid interior
            x0 = int(np.clip(round(slack_x * rng.beta(2.0, 2.0)), 0, slack_x))
            y0 = int(np.clip(round(slack_y * rng.beta(1.8, 2.2)), 0, slack_y))

        clipped_pixels = _paste_count_clipped(canvas, mask, x0, y0)
        if clipped_pixels != 0:
            raise AssertionError(f"Digit {label} clipped {clipped_pixels} pixels")

        bbox_native = (
            int(x0 // SS),
            int(y0 // SS),
            int((x0 + mw + SS - 1) // SS),
            int((y0 + mh + SS - 1) // SS),
        )
        # Subtle motion smear on a small fraction (still crisp and completely legible)
        if rng.random() < 0.10:
            smear_px = rng.uniform(1.2, 2.2)

    else:
        # --- Class N (class 10): mid-turn, clipped, smeared, degraded, or blank ---
        target_h_frac = rng.uniform(0.72, 0.94)
        target_zero_asp = rng.uniform(0.50, 0.68)
        condense = float(np.clip(target_zero_asp / zero_aspect, 0.72, 1.15))
        dilate = rng.uniform(*face.dilate_range)
        angle = rng.uniform(-5.0, 5.0)
        perspective = rng.uniform(0.0, 0.04) if rng.random() < 0.45 else 0.0
        h_curve = rng.uniform(0.0, 0.03)
        v_fore = rng.uniform(0.08, 0.32)

        if bucket in ("mid_turn", "smeared"):
            # Two consecutive (or occasionally arbitrary) digits scrolling vertically on the drum
            d1 = int(rng.integers(0, 10))
            d2 = (d1 + 1) % 10 if rng.random() < 0.82 else int(rng.choice([k for k in range(10) if k != d1]))
            # 35% subtle peek-in transitions (primary digit shifted off-center while neighbor
            # peeks 4-12 native px into top/bottom); 65% classic 24%-76% mid-turn splits.
            if bucket == "mid_turn" and rng.random() < 0.35:
                pitch = rng.uniform(0.96, 1.12) * h_ss
                phase = rng.uniform(0.14, 0.24) if rng.random() < 0.5 else rng.uniform(0.76, 0.86)
            else:
                pitch = rng.uniform(1.04, 1.28) * h_ss
                phase = rng.uniform(0.24, 0.76)
            cy_top = (0.5 - phase) * pitch + (h_ss - pitch) * 0.5
            cy_bot = cy_top + pitch
            x_jitter = rng.uniform(-0.08, 0.08) * w_ss
            for char, cy_ss in ((str(d1), cy_top), (str(d2), cy_bot)):
                use_mech = (char in ("1", "4", "6", "9")) and (rng.random() < 0.14)
                m = _render_warped_glyph(
                    face,
                    char,
                    target_h_frac * h_ss,
                    condense,
                    dilate,
                    angle + rng.uniform(-1.0, 1.0),
                    perspective,
                    h_curve,
                    v_fore,
                    False,
                    rng,
                    use_mech_variant=use_mech,
                )
                x0 = round(w_ss * 0.5 + x_jitter - m.shape[1] * 0.5)
                y0 = round(cy_ss - m.shape[0] * 0.5)
                clipped_pixels += _paste_count_clipped(canvas, m, x0, y0)
            if bucket == "smeared":
                smear_px = rng.uniform(7.5, 16.0)

        elif bucket == "clipped":
            # Single digit cut by at least one frame edge (12%-52% cut off)
            char = str(int(rng.integers(0, 10)))
            m = _render_warped_glyph(
                face,
                char,
                target_h_frac * h_ss,
                condense,
                dilate,
                angle,
                perspective,
                h_curve,
                v_fore,
                False,
                rng,
            )
            mh, mw = m.shape
            cut_frac = rng.uniform(0.16, 0.52)
            side = str(rng.choice(("top", "bottom", "left", "right"), p=(0.30, 0.30, 0.20, 0.20)))
            if side == "top":
                y0 = -max(round(3.5 * SS), round(cut_frac * mh))
                x0 = round((w_ss - mw) * 0.5 + rng.uniform(-0.12, 0.12) * w_ss)
            elif side == "bottom":
                y0 = h_ss - mh + max(round(3.5 * SS), round(cut_frac * mh))
                x0 = round((w_ss - mw) * 0.5 + rng.uniform(-0.12, 0.12) * w_ss)
            elif side == "left":
                x0 = -max(round(3.5 * SS), round(cut_frac * mw))
                y0 = round((h_ss - mh) * 0.5 + rng.uniform(-0.10, 0.10) * h_ss)
            else:
                x0 = w_ss - mw + max(round(3.5 * SS), round(cut_frac * mw))
                y0 = round((h_ss - mh) * 0.5 + rng.uniform(-0.10, 0.10) * h_ss)
            clipped_pixels = _paste_count_clipped(canvas, m, x0, y0)

            # Occasionally include a sliver of the neighbouring wheel on horizontal clipping
            if side in ("left", "right") and rng.random() < 0.35:
                other = str(int(rng.integers(0, 10)))
                om = _render_warped_glyph(
                    face, other, target_h_frac * h_ss, condense, dilate, angle, 0.0, 0.0, 0.0, False, rng
                )
                ox0 = w_ss - round(rng.uniform(0.12, 0.32) * om.shape[1]) if side == "left" else -round(
                    rng.uniform(0.68, 0.88) * om.shape[1]
                )
                _paste_count_clipped(canvas, om, ox0, y0)

        elif bucket == "degraded":
            # Illegible digit: severe fade, blinding glare, extreme defocus, or heavy grime
            char = str(int(rng.integers(0, 10)))
            m = _render_warped_glyph(
                face, char, target_h_frac * h_ss, condense, dilate, angle, perspective, h_curve, v_fore, False, rng
            )
            mh, mw = m.shape
            x0 = round((w_ss - mw) * 0.5 + rng.uniform(-0.08, 0.08) * w_ss)
            y0 = round((h_ss - mh) * 0.5 + rng.uniform(-0.08, 0.08) * h_ss)
            _paste_count_clipped(canvas, m, x0, y0)

            mode = int(rng.integers(0, 4))
            if mode == 0:
                # Severe ink fade / washout — genuinely unreadable (delta <= 10 gray levels)
                ink_rgb = bg_rgb + (ink_rgb - bg_rgb) * rng.uniform(0.02, 0.08)
                extra_blur = rng.uniform(1.4, 2.4)
            elif mode == 1:
                # Extreme defocus blur — strokes completely dissolved
                extra_blur = rng.uniform(3.8, 5.8)
            elif mode == 2:
                # Blinding LED glare wiping out the digit
                blinding_glare = True
                extra_blur = rng.uniform(1.2, 2.2)
            else:
                # Heavy dirt/water occlusion + washout
                heavy_dirt = True
                ink_rgb = bg_rgb + (ink_rgb - bg_rgb) * rng.uniform(0.06, 0.16)
                extra_blur = rng.uniform(1.8, 3.0)

        else:
            # Blank / empty window (plain drum, dark/bright occluded camera, bezel only)
            if rng.random() < 0.35:
                # Flat/uniform wall or occluded sensor
                g = rng.uniform(15.0, 235.0)
                bg_rgb = np.clip(g + rng.normal(0.0, 8.0, 3).astype(np.float32), 5.0, 250.0)

    # --- Ink wear / patchy print density ---
    wear_strength = rng.uniform(0.02, 0.14) if label in DIGITS else rng.uniform(0.05, 0.25)
    wear = 1.0 - (_smooth_noise((h_ss, w_ss), max(6, h_ss // 10), rng) ** 2) * wear_strength
    density = np.clip(canvas * wear, 0.0, 1.0)

    # --- Composite ink onto drum surface, then apply cylindrical drum lighting ---
    img = np.broadcast_to(bg_rgb, (h_ss, w_ss, 3)).astype(np.float32).copy()
    img = img + (ink_rgb[None, None, :] - img) * density[:, :, None]

    _add_drum_ticks_and_bezel_frame(img, ink_rgb, regime, rng, is_mid_turn=(bucket == "mid_turn"))

    mult, spec = _drum_shading(h_ss, w_ss, regime, rng)
    img = img * mult[:, :, None] + spec[:, :, None]

    if blinding_glare:
        ys = np.linspace(-1.0, 1.0, h_ss, dtype=np.float32)[:, None]
        xs = np.linspace(-1.0, 1.0, w_ss, dtype=np.float32)[None, :]
        glare_y = np.exp(-0.5 * ((ys - rng.uniform(-0.3, 0.3)) / rng.uniform(0.45, 0.9)) ** 2)
        glare_x = np.exp(-0.5 * ((xs - rng.uniform(-0.3, 0.3)) / rng.uniform(0.55, 1.0)) ** 2)
        glare = glare_y * glare_x
        alpha = np.clip(glare * rng.uniform(0.85, 1.0), 0.0, 0.96)
        img = img * (1.0 - alpha[:, :, None]) + 250.0 * alpha[:, :, None]

    # --- Downsample to native crop size (40x60) like a lens + sensor pixel grid ---
    native_pil = Image.fromarray(np.clip(img, 0.0, 255.0).astype(np.uint8)).resize(
        (width, height), Image.LANCZOS
    )
    # Optionally simulate a lower-resolution source camera upsampled/cropped (18% general,
    # 10% this_cam to cover low-res 18x32 captures)
    if (regime != "this_cam" and rng.random() < 0.18) or (
        regime == "this_cam" and rng.random() < 0.10
    ):
        low_w = int(rng.integers(max(16, width // 2 - 2), max(18, int(width * 0.78))))
        low_h = max(24, round(low_w * height / width))
        native_pil = native_pil.resize((low_w, low_h), Image.BILINEAR).resize(
            (width, height), Image.BILINEAR
        )

    arr = np.asarray(native_pil, dtype=np.float32)

    # Dirt, water marks, scratches on the cover glass (at native resolution)
    arr = _add_dirt_and_watermarks(arr, rng, mild=(not heavy_dirt))

    # Vertical motion smear along drum rotation
    if smear_px > 0.0:
        arr = _motion_smear_vertical(arr, smear_px)

    # Lens defocus blur: keep ~45% of general crops crisp (0.0-0.35)
    # density, and 55% mildly defocused (0.35-1.05).
    if regime == "this_cam":
        base_blur = rng.uniform(0.15, 0.55)
    elif rng.random() < 0.45:
        base_blur = rng.uniform(0.0, 0.35)
    else:
        base_blur = rng.uniform(0.35, 1.05)
    blur_sigma = base_blur + extra_blur
    pil = Image.fromarray(np.clip(arr, 0.0, 255.0).astype(np.uint8))
    if blur_sigma > 0.05:
        pil = pil.filter(ImageFilter.GaussianBlur(blur_sigma))

    # Camera ISP sharpening halo (OV2640/OV5640 ESP32-CAM ISP overshoot)
    if (regime == "this_cam" and rng.random() < 0.85) or (
        regime != "this_cam" and extra_blur < 0.5 and rng.random() < 0.40
    ):
        pil = pil.filter(
            ImageFilter.UnsharpMask(
                radius=rng.uniform(0.7, 1.4),
                percent=int(rng.uniform(35, 100)),
                threshold=int(rng.integers(1, 4)),
            )
        )

    arr = np.asarray(pil, dtype=np.float32)

    # Exposure, gamma, white-balance & sensor noise (shot + read + slight chroma)
    gamma = rng.uniform(0.92, 1.08) if regime == "this_cam" else rng.uniform(0.80, 1.25)
    arr = 255.0 * np.power(np.clip(arr / 255.0, 0.0, 1.0), gamma)
    gain = rng.uniform(0.94, 1.06) if regime == "this_cam" else rng.uniform(0.84, 1.16)
    wb = np.array([rng.uniform(0.97, 1.03), 1.0, rng.uniform(0.97, 1.03)], dtype=np.float32)
    arr = arr * gain * wb[None, None, :]

    read_sigma = rng.uniform(1.2, 3.5) if regime == "this_cam" else rng.uniform(1.5, 6.5)
    shot_sigma = rng.uniform(0.0, 0.25) * np.sqrt(np.clip(arr, 0.0, 255.0))
    luma_noise = rng.normal(0.0, 1.0, (height, width, 1)).astype(np.float32) * (
        read_sigma * 0.7 + shot_sigma.mean(axis=2, keepdims=True)
    )
    chroma_noise = rng.normal(0.0, read_sigma * 0.55, (height, width, 3)).astype(np.float32)
    arr = np.clip(arr + luma_noise + chroma_noise, 0.0, 255.0)

    out_u8 = arr.astype(np.uint8)
    if jpeg_roundtrip:
        q = int(rng.integers(74, 90) if regime == "this_cam" else rng.integers(45, 92))
        buf = BytesIO()
        Image.fromarray(out_u8).save(buf, format="JPEG", quality=q, subsampling=2)
        buf.seek(0)
        with Image.open(buf) as decoded:
            out_u8 = np.asarray(decoded.convert("RGB"), dtype=np.uint8)

    return RenderedSample(
        image=out_u8,
        label=label,
        bucket=bucket,
        face=face.name,
        family=face.family,
        regime=regime,
        glyph_bbox=bbox_native,
        clipped_pixels=clipped_pixels,
    )


def n_bucket_plan(n_count: int, rng: np.random.Generator) -> list[str]:
    """Deterministic exact counts for each N failure bucket, shuffled."""
    plan: list[str] = []
    for name in N_BUCKETS:
        plan.extend([name] * round(n_count * N_BUCKET_SHARE[name]))
    if len(plan) < n_count:
        plan.extend([N_BUCKETS[0]] * (n_count - len(plan)))
    order = rng.permutation(len(plan))
    return [plan[i] for i in order[:n_count]]


def _worker_chunk(
    args: tuple[list[tuple[str, str, int, int]], str, int, int]
) -> dict[str, dict[str, int]]:
    """Render and write a chunk of (label, bucket, index, seed_int) specs."""
    specs, out_dir_str, width, height = args
    out_dir = Path(out_dir_str)
    faces = available_faces()
    weights = np.array([f.weight for f in faces], dtype=np.float64)
    weights /= weights.sum()

    face_counts: dict[str, int] = {}
    family_counts: dict[str, int] = {}
    regime_counts: dict[str, int] = {}
    bucket_counts: dict[str, int] = {}

    for label, bucket, index, item_seed in specs:
        rng = np.random.default_rng(item_seed)
        sample = render_sample(label, bucket, faces, weights, rng, width, height)
        quality = int(rng.integers(74, 90) if sample.regime == "this_cam" else rng.integers(45, 92))
        path = out_dir / f"{label}_gen_{index:05d}.jpg"
        Image.fromarray(sample.image).save(path, format="JPEG", quality=quality, subsampling=2)

        face_counts[sample.face] = face_counts.get(sample.face, 0) + 1
        family_counts[sample.family] = family_counts.get(sample.family, 0) + 1
        regime_counts[sample.regime] = regime_counts.get(sample.regime, 0) + 1
        bucket_counts[sample.bucket] = bucket_counts.get(sample.bucket, 0) + 1

    return {
        "faces": face_counts,
        "families": family_counts,
        "regimes": regime_counts,
        "buckets": bucket_counts,
    }


def generate_dataset(
    out_dir: Path,
    per_class: int,
    n_count: int,
    width: int,
    height: int,
    seed: int,
    workers: int = 8,
    clean: bool = False,
) -> dict[str, dict[str, int]]:
    """Generate a full deterministic dataset across 0-9 and N into `out_dir`."""
    faces = available_faces()
    families = sorted({f.family for f in faces})
    if len(families) < 10:
        raise RuntimeError(f"Expected >= 10 distinct font families, found only {len(families)}")

    out_dir.mkdir(parents=True, exist_ok=True)
    if clean:
        for old in out_dir.glob("*.jpg"):
            old.unlink()
        manifest = out_dir / "group_holdout_manifest.json"
        if manifest.exists():
            manifest.unlink()

    master_rng = np.random.default_rng(seed)
    n_plan = n_bucket_plan(n_count, master_rng)

    # Build deterministic per-item specs and independent uint64 seeds so parallel execution
    # produces bit-for-bit identical files regardless of --workers.
    specs: list[tuple[str, str, int, int]] = []
    total_items = len(DIGITS) * per_class + n_count
    ss = np.random.SeedSequence(seed)
    child_seeds = [int(s.generate_state(1, dtype=np.uint64)[0]) for s in ss.spawn(total_items)]

    cursor = 0
    for digit in DIGITS:
        for idx in range(per_class):
            specs.append((digit, "digit", idx, child_seeds[cursor]))
            cursor += 1
    for idx in range(n_count):
        specs.append(("N", n_plan[idx], idx, child_seeds[cursor]))
        cursor += 1

    merged: dict[str, dict[str, int]] = {
        "faces": {},
        "families": {},
        "regimes": {},
        "buckets": {},
    }

    n_workers = max(1, min(workers, os.cpu_count() or 1))
    if n_workers == 1 or len(specs) < 64:
        partials = [_worker_chunk((specs, str(out_dir), width, height))]
    else:
        chunk_size = max(1, (len(specs) + n_workers * 4 - 1) // (n_workers * 4))
        chunks = [
            (specs[i : i + chunk_size], str(out_dir), width, height)
            for i in range(0, len(specs), chunk_size)
        ]
        with ProcessPoolExecutor(max_workers=n_workers) as pool:
            partials = list(pool.map(_worker_chunk, chunks))

    for part in partials:
        for key, counts in part.items():
            for name, count in counts.items():
                merged[key][name] = merged[key].get(name, 0) + count

    return merged


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="Output directory for generated JPEGs")
    parser.add_argument("--per-class", type=int, default=4000, help="Images per digit class 0-9")
    parser.add_argument(
        "--n-count",
        type=int,
        default=None,
        help="Images for class N (default: 1.5x --per-class to cover all N failure modes)",
    )
    parser.add_argument("--size", default="40x60", help="Native WxH crop size (default: 40x60)")
    parser.add_argument("--seed", type=int, default=42, help="Deterministic RNG seed")
    parser.add_argument("--workers", type=int, default=8, help="Parallel CPU worker processes")
    parser.add_argument(
        "--clean",
        action="store_true",
        help="Remove existing .jpg files and holdout manifest in --out before generating",
    )
    args = parser.parse_args()

    width, height = parse_size(args.size)
    n_count = args.n_count if args.n_count is not None else round(args.per_class * 1.5)
    t0 = time.perf_counter()
    stats = generate_dataset(
        args.out,
        per_class=args.per_class,
        n_count=n_count,
        width=width,
        height=height,
        seed=args.seed,
        workers=args.workers,
        clean=args.clean,
    )
    elapsed = time.perf_counter() - t0
    total = args.per_class * 10 + n_count
    print(
        f"Generated {total:,} crops ({args.per_class} x 10 digits + {n_count} N) "
        f"into {args.out} in {elapsed:.1f}s ({total / elapsed:.0f} img/s)"
    )
    print(f"Font families ({len(stats['families'])}): " + ", ".join(sorted(stats["families"])))
    print(
        "Regimes: "
        + ", ".join(f"{k}={v}" for k, v in sorted(stats["regimes"].items(), key=lambda x: -x[1]))
    )
    print(
        "Buckets: "
        + ", ".join(f"{k}={v}" for k, v in sorted(stats["buckets"].items(), key=lambda x: -x[1]))
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
