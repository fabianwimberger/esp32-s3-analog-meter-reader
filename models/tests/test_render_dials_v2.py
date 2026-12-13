"""Unit tests verifying v2 dial renderer geometry, style coverage, and label accuracy."""

from __future__ import annotations

import io
import math

import numpy as np
from PIL import Image

from common.data import percent_label
from scripts.render_dials_v2 import (
    CANVAS_SIZE,
    STYLE_WEIGHTS,
    NeedleSpec,
    _apply_homography_pt,
    _build_schedule,
    _clock_unit,
    _draw_needle_mask,
    _draw_pressure_gauge_face,
    build_camera_homography,
    render_one_dial,
    solve_prewarp_angle,
)


def _circ_err(a: float, b: float, scale: float = 100.0) -> float:
    d = abs(a - b) % scale
    return min(d, scale - d)


def test_v2_homography_prewarp_angle_exact() -> None:
    """Post-warp needle ray matches target angle to < 0.01 deg with tilt + perspective."""
    rng = np.random.default_rng(11)
    for step in (0, 7, 19, 25, 37, 50, 68, 75, 93, 99):
        target_deg = step * 3.6
        H = build_camera_homography(
            CANVAS_SIZE,
            rot_deg=11.5,
            persp_strength=0.05,
            rng=rng,
            tilt_bias=(0.025, -0.02),
        )
        pivot = (CANVAS_SIZE * 0.58, CANVAS_SIZE * 0.42)
        tip_r = 92.0
        pre_deg = solve_prewarp_angle(H, pivot, tip_r, target_deg)
        ux, uy = _clock_unit(pre_deg)
        p0 = _apply_homography_pt(H, pivot[0], pivot[1])
        p1 = _apply_homography_pt(H, pivot[0] + tip_r * ux, pivot[1] + tip_r * uy)
        actual_deg = math.degrees(math.atan2(p1[0] - p0[0], -(p1[1] - p0[1]))) % 360.0
        assert _circ_err(actual_deg, target_deg, 360.0) < 0.01


def test_v2_rendered_red_needle_pixel_angle_matches_label() -> None:
    """Rendered red teardrop needle outer pixel centroid matches filename label."""
    rng = np.random.default_rng(23)
    for step in range(0, 100, 5):
        jpg, info = render_one_dial(step, "meter_cluster_teardrop", rng, clean_test=True)
        fname = f"{step:02d}pct_meter_cluster_teardrop_000001.jpg"
        assert percent_label(fname[:-4]) == float(step)

        arr = np.array(Image.open(io.BytesIO(jpg)).convert("RGB"), dtype=np.float32)
        h, w, _ = arr.shape
        px, py = info["pivot_norm"][0] * w, info["pivot_norm"][1] * h
        yy, xx = np.mgrid[0:h, 0:w]
        dist = np.sqrt((xx - px) ** 2 + (yy - py) ** 2)
        redness = arr[..., 0] - 0.5 * (arr[..., 1] + arr[..., 2])
        outer_red = (redness > 50.0) & (dist > w * 0.24) & (dist < w * 0.48)
        assert outer_red.sum() >= 12, f"step={step}: too few outer red pixels"
        mx = float(xx[outer_red].mean())
        my = float(yy[outer_red].mean())
        measured_step = (math.degrees(math.atan2(mx - px, -(my - py))) % 360.0) / 3.6
        err = _circ_err(measured_step, float(step), 100.0)
        assert err < 1.2, f"step={step}: measured {measured_step:.2f} (err={err:.2f})"


def test_v2_all_styles_render_and_schedule_uniform() -> None:
    """Every style renders cleanly and the 120k schedule covers all 100 steps per style."""
    rng = np.random.default_rng(101)
    needles_seen: set[str] = set()
    hubs_seen: set[str] = set()
    scales_seen: set[str] = set()
    for style, _ in STYLE_WEIGHTS:
        for step in (0, 25, 50, 75):
            jpg, info = render_one_dial(step, style, rng)
            assert len(jpg) > 400
            needles_seen.add(info["needle_shape"])
            hubs_seen.add(info["hub_style"])
            scales_seen.add(info["scale_kind"])

    # Verify required needle & hub diversity shows up in a small sample
    assert {"teardrop", "straight_tapered", "arrow", "counterweight", "bent_tip"} <= needles_seen or len(needles_seen) >= 5
    assert len(hubs_seen) >= 4
    assert "ticks_only" in scales_seen

    jobs = _build_schedule(count=120000, seed=2026)
    assert len(jobs) == 120000
    assert len(STYLE_WEIGHTS) == 21
    by_style: dict[str, list[int]] = {s: [0] * 100 for s, _ in STYLE_WEIGHTS}
    for _, st, style, _ in jobs:
        by_style[style][st] += 1
    for style, counts in by_style.items():
        assert min(counts) == max(counts), f"{style}: non-uniform step coverage {min(counts)}..{max(counts)}"
        assert min(counts) >= 30


def test_long_tail_needle_tip_points_at_angle() -> None:
    """The thin outer half of a long-tail needle carries the label, the thick tail opposes it."""
    rng = np.random.default_rng(5)
    c = CANVAS_SIZE / 2
    yy, xx = np.mgrid[0:CANVAS_SIZE, 0:CANVAS_SIZE]
    dist = np.hypot(xx - c, yy - c)
    spec = NeedleSpec("long_tail", 110.0, 14.0, (20.0, 20.0, 20.0), 60.0, "rivet")
    for deg in range(0, 360, 30):
        mask, _ = _draw_needle_mask(c, c, float(deg), spec, rng)
        for region, expected in ((dist > 80, deg), ((dist > 30) & (dist < 60), deg + 180)):
            ux, uy = _clock_unit(float(expected))
            side = region & ((xx - c) * ux + (yy - c) * uy > 0) & (mask > 128)
            measured = math.degrees(math.atan2(xx[side].mean() - c, -(yy[side].mean() - c)))
            assert _circ_err(measured, expected, 360.0) < 1.5


def test_pressure_gauge_face_draws_filled_sectors() -> None:
    """A good share of gauge faces has a coloured sector reaching in to the pivot."""
    rng = np.random.default_rng(3)
    c = CANVAS_SIZE // 2
    filled = 0
    for _ in range(60):
        blank = np.full((CANVAS_SIZE, CANVAS_SIZE, 3), 230.0, dtype=np.float32)
        face, kind = _draw_pressure_gauge_face(blank, c, c, 120.0, 90.0, False, rng)
        assert kind == "partial_sweep"
        near = np.asarray(face)[c - 18 : c + 18, c - 18 : c + 18]
        filled += int(((near.max(axis=2) - near.min(axis=2)) > 40).mean() > 0.03)
    assert 20 <= filled <= 50
