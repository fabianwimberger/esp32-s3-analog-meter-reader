"""Deterministic, persisted, leak-free train/holdout split.

A fresh random split on every run means held-out data eventually gets trained on across
runs, and there is no fixed set to compare an old model against a new one on. Splitting
by image also leaks: the crops of one capture are near-duplicates a few pixels apart, so
the holdout would measure memorisation, not generalization. Groups are whole captures
(every ROI crop of one shot), written once and reused - regenerate only by deleting the
manifest file, deliberately.
"""

from __future__ import annotations

import json
import math
import random
import re
from collections.abc import Callable
from pathlib import Path

_CAPTURE = re.compile(r"\d{8}-\d{6}")


def capture_group(path: Path, data_dir: Path) -> str:
    """Group key: one capture and all its crops.

    Device crops carry the source capture's `YYYYMMDD-HHMMSS` timestamp, so every
    neighbouring ROI crop of that shot shares one key. A crop without a timestamp is its
    own group - nothing links it visibly to another.
    """
    rel = path.relative_to(data_dir)
    source = rel.parts[0] if len(rel.parts) > 1 else ""
    match = _CAPTURE.search(path.name)
    return f"{source}:{match.group(0)}" if match else str(rel)


def get_or_create_group_holdout(
    all_paths: list[Path],
    data_dir: Path,
    group_fn: Callable[[Path, Path], str] = capture_group,
    holdout_fraction: float = 0.2,
    seed: int = 42,
    manifest_name: str = "group_holdout_manifest.json",
) -> tuple[list[Path], list[Path]]:
    """Persisted holdout of whole capture groups, not random images.

    The manifest stores the held-out group names; a later run reuses it, so the same
    crops stay out of training until someone deletes the file.
    """
    manifest_path = data_dir / manifest_name

    groups: dict[str, list[Path]] = {}
    for p in all_paths:
        groups.setdefault(group_fn(p, data_dir), []).append(p)
    group_names = sorted(groups)

    if manifest_path.exists():
        holdout_groups = set(json.loads(manifest_path.read_text()))
        holdout_groups &= set(group_names)  # ignore groups with no files anymore
    else:
        if len(group_names) < 2:
            raise SystemExit(
                f"group holdout needs >= 2 capture groups under {data_dir} "
                f"(found {len(group_names)}); add more capture groups"
            )
        rng = random.Random(seed)
        shuffled = list(group_names)
        rng.shuffle(shuffled)
        n_holdout = max(1, math.ceil(len(shuffled) * holdout_fraction))
        holdout_groups = set(shuffled[:n_holdout])
        manifest_path.write_text(json.dumps(sorted(holdout_groups), indent=2))

    train_paths = [p for p in all_paths if group_fn(p, data_dir) not in holdout_groups]
    holdout_paths = [p for p in all_paths if group_fn(p, data_dir) in holdout_groups]
    if not holdout_paths:
        raise SystemExit(
            f"holdout manifest {manifest_path} matches no current capture - "
            "delete it to draw a fresh split"
        )
    return train_paths, holdout_paths
