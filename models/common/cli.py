from __future__ import annotations

import argparse
from pathlib import Path


def train_arg_parser(description: str, default_size: str) -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument(
        "--version", type=int, required=True, help="model version number, e.g. 100 for v1.00"
    )
    parser.add_argument("--size", default=default_size, help="architecture size variant")
    parser.add_argument(
        "--data-dir", type=Path, default=Path("data/raw"), help="labeled image directory"
    )
    parser.add_argument(
        "--epochs", type=int, default=400, help="max epochs (early stopping applies)"
    )
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--output-dir", type=Path, default=Path("output"))
    parser.add_argument("--optimizer", default="rmsprop", choices=["rmsprop", "adam", "adadelta"])
    parser.add_argument(
        "--lr", type=float, default=None, help="overrides the optimizer's default LR"
    )
    parser.add_argument(
        "--seed", type=int, default=None, help="fixes shuffle/split/init for reproducibility"
    )
    parser.add_argument(
        "--input-size",
        type=int,
        default=None,
        help="square model input in px (e.g. 48, 64) - images are stored at source "
        "resolution and resized at train time; default: family input shape",
    )
    parser.add_argument(
        "--vram-limit-gb",
        type=float,
        default=4.0,
        help="hard-cap this process's GPU VRAM (tiny models - keeps the rest free for "
        "other apps; 0 = no cap)",
    )
    parser.add_argument("--patience", type=int, default=25, help="EarlyStopping patience")
    parser.add_argument(
        "--include-holdout",
        action="store_true",
        help="train on the persisted capture holdout too (final-deployment run, not "
        "model-selection - the manifest is kept either way, so future comparisons still "
        "have a stable reference; this run's own holdout number is no longer meaningful "
        "once trained on it)",
    )
    return parser
