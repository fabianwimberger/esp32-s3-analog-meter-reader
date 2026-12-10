"""Tests for the synthetic digit-wheel generator (`scripts/generate_digits.py`).

Verifies the hard requirements:
- >= 10 distinct industrial font families available
- Strict label rule: 0-9 crops never clip any ink pixel outside the frame
- Class N buckets genuinely clip, scroll mid-turn, smear, degrade, or leave blank
- Filenames round-trip cleanly through `common.data.digit_leading_char_label`
- Bit-for-bit deterministic from seed across single-worker and multi-worker runs
"""

from __future__ import annotations

import importlib.util
import sys
from collections import Counter
from pathlib import Path

import numpy as np
import pytest

from common.data import digit_leading_char_label

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "generate_digits.py"


def _load_module():
    spec = importlib.util.spec_from_file_location("generate_digits_under_test", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


@pytest.fixture(scope="module")
def gen():
    return _load_module()


@pytest.fixture(scope="module")
def faces_and_weights(gen):
    faces = gen.available_faces()
    weights = np.array([f.weight for f in faces], dtype=np.float64)
    weights /= weights.sum()
    return faces, weights


def test_at_least_thirty_distinct_font_families(gen):
    faces = gen.available_faces()
    families = {f.family for f in faces}
    assert len(families) >= 30, f"expected >= 30 families, got {sorted(families)}"


def test_digit_label_rule_zero_clipped_pixels(gen, faces_and_weights):
    faces, weights = faces_and_weights
    rng = np.random.default_rng(123)
    for digit in gen.DIGITS:
        for _ in range(15):
            sample = gen.render_sample(digit, "digit", faces, weights, rng, 40, 60)
            assert sample.label == digit
            assert sample.clipped_pixels == 0
            assert sample.glyph_bbox is not None
            x0, y0, x1, y1 = sample.glyph_bbox
            assert 0 <= x0 < x1 <= 40
            assert 0 <= y0 < y1 <= 60
            assert sample.image.shape == (60, 40, 3)
            assert sample.image.dtype == np.uint8


def test_n_buckets_satisfy_failure_modes(gen, faces_and_weights):
    faces, weights = faces_and_weights
    rng = np.random.default_rng(456)
    for bucket in ("mid_turn", "clipped", "bezel_masked"):
        for _ in range(12):
            sample = gen.render_sample("N", bucket, faces, weights, rng, 40, 60)
            assert sample.label == "N"
            assert sample.glyph_bbox is None
            assert sample.clipped_pixels > 0, f"{bucket} must clip ink at aperture/frame boundary"
    for bucket in ("smeared", "degraded", "blank", "occluded", "glare_washout"):
        sample = gen.render_sample("N", bucket, faces, weights, rng, 40, 60)
        assert sample.label == "N"
        assert sample.glyph_bbox is None
        assert sample.image.shape == (60, 40, 3)


def test_filenames_round_trip_and_deterministic_across_workers(gen, tmp_path):
    dir_single = tmp_path / "single"
    dir_multi = tmp_path / "multi"
    gen.generate_dataset(dir_single, per_class=3, n_count=5, width=40, height=60, seed=99, workers=1)
    gen.generate_dataset(dir_multi, per_class=3, n_count=5, width=40, height=60, seed=99, workers=2)

    single_files = sorted(dir_single.glob("*.jpg"))
    multi_files = sorted(dir_multi.glob("*.jpg"))
    assert [p.name for p in single_files] == [p.name for p in multi_files]
    for a, b in zip(single_files, multi_files, strict=True):
        assert a.read_bytes() == b.read_bytes()

    labels = [digit_leading_char_label(p.stem) for p in single_files]
    assert all(lbl is not None for lbl in labels)
    counts = Counter(int(lbl) for lbl in labels)
    expected = {**{d: 3 for d in range(10)}, 10: 5}
    assert counts == expected
