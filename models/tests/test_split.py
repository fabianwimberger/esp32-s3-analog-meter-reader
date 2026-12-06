"""Pin the leakage rule of the capture holdout: crops of one shot never split apart."""

from __future__ import annotations

import json

from common.split import capture_group, get_or_create_group_holdout


def _paths(tmp_path, names):
    data = tmp_path / "raw" / "device-a"
    data.mkdir(parents=True)
    return data, [data / name for name in names]


def test_capture_group_keeps_all_crops_of_one_shot_together(tmp_path) -> None:
    data, paths = _paths(
        tmp_path,
        [
            "0_main_dig1_20240314-192710.jpg",
            "1_main_dig2_20240314-192710.jpg",
            "N_main_dig3_20240314-192710.jpg",
            "2_main_dig1_20240314-192810.jpg",
            "3_cam0_dig2.jpg",
        ],
    )
    groups = [capture_group(p, data) for p in paths]
    assert groups[0] == groups[1] == groups[2]
    assert groups[3] != groups[0]
    assert groups[4] != groups[3]


def test_holdout_never_splits_a_capture(tmp_path) -> None:
    names = [
        f"{label}_main_dig{roi}_{timestamp}.jpg"
        for timestamp in ("20240314-192710", "20240314-193000", "20240315-101500")
        for roi in range(1, 4)
        for label in (0, 1)
    ]
    data, paths = _paths(tmp_path, names)

    train, holdout = get_or_create_group_holdout(paths, data, holdout_fraction=0.34, seed=1)

    def captures(items):
        return {capture_group(p, data) for p in items}

    assert captures(train) & captures(holdout) == set()
    assert set(train) | set(holdout) == set(paths)
    assert len(captures(holdout)) == 2  # ceil(3 groups * 0.34), never a partial capture

    # Persisted: a second call reuses the manifest instead of redrawing.
    manifest = json.loads((data / "group_holdout_manifest.json").read_text())
    assert manifest == sorted(captures(holdout))
    train2, holdout2 = get_or_create_group_holdout(paths, data, holdout_fraction=0.34, seed=99)
    assert set(holdout2) == set(holdout)
    assert set(train2) == set(train)
