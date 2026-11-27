"""Determinism regardless of the worker count (task 18.8, 04b §10, D-256)."""

from pathlib import Path

import numpy as np
import pytest
import xxhash
import yaml

from avis_world import cli
from avis_world.mesh import SeenCells, seen_counts
from avis_world.parallel import NATIVE_THREAD_VARIABLES, TilePool
from scenes import CAR, ROAD, Scene, box, pose, write_scene

WALL = 11
SPACING = 0.1
PARKED = (40.0, -3.0)


def long_street() -> Scene:
    """A 100 m road with a wall along it, so the build has several leaf tiles and LOD cells; a parked car
    with nothing recorded under it (a filled hole) and one driving past (removed)."""
    x, y = np.meshgrid(np.arange(-10.0, 90.0, SPACING), np.arange(-5.0, 5.0, SPACING))
    road = np.column_stack([x.ravel(), y.ravel(), np.zeros(x.size)])
    road = road[~((np.abs(road[:, 0] - PARKED[0]) < 2.25) & (np.abs(road[:, 1] - PARKED[1]) < 0.95))]
    x, z = np.meshgrid(np.arange(-10.0, 90.0, SPACING), np.arange(0.05, 2.5, SPACING))
    wall = np.column_stack([x.ravel(), np.full(x.size, 5.0), z.ravel()])
    fused = np.vstack([road, wall])
    classes = np.concatenate([np.full(len(road), ROAD), np.full(len(wall), WALL)]).astype(np.uint8)
    normals = np.vstack([np.tile([0.0, 0.0, 1.0], (len(road), 1)), np.tile([0.0, -1.0, 0.0], (len(wall), 1))])
    frames = 20
    scene = Scene(frames=frames, positions=[(4.0 * f, 0.0, 0.0) for f in range(frames)], fused=(fused, classes, normals))
    scene.objects = [box(1, (PARKED[0], PARKED[1], 0.8)), box(2, (0.0, 3.0, 0.8), dynamic=True)]
    scene.tracks = {2: {frame: pose((3.0 * frame, 3.0, 0.8)) for frame in range(frames)}}
    for frame in range(frames):
        near = np.abs(fused[:, 0] - 4.0 * frame) < 15.0
        scene.sweeps[frame] = fused[near][frame % 4::4]
    return scene


CONFIGURATION = {
    "avis_pipeline": 1, "name": "long_street", "source": {"pack": "street"}, "rig": {"lidars": ["velodyne"]},
    "world": {"name": "Long street", "licence": "CC0-1.0"},
    "stages": {"deskew": {"point_time": "instantaneous"}, "dynamic_removal": {"methods": ["boxes", "free_space"]},
               "surface": {"voxel": {"near": 0.2, "middle": 0.2, "far": 0.25}}, "appearance": {"textures": False}},
}


def files_of(pack: Path) -> dict[str, str]:
    return {path.relative_to(pack).as_posix(): xxhash.xxh3_64_hexdigest(path.read_bytes())
            for path in sorted(pack.rglob("*")) if path.is_file()}


@pytest.fixture(scope="module")
def builds(tmp_path_factory):
    """The same configuration built with 1 and with 8 workers, each into a clean directory of the same name."""
    root = tmp_path_factory.mktemp("determinism")
    write_scene(root / "street", long_street())
    (root / "street.yaml").write_text(yaml.safe_dump(CONFIGURATION), encoding="utf-8")
    packs = {}
    for threads in (1, 8):
        packs[threads] = root / f"threads_{threads}" / "long_street"
        assert cli.main(["build", str(root / "street.yaml"), "--output", str(packs[threads]),
                         "--threads", str(threads)]) == 0
    return root, packs


def test_one_and_eight_workers_write_the_same_bytes(builds):
    _, packs = builds
    one, eight = files_of(packs[1]), files_of(packs[8])
    assert one == eight
    tiles = [name for name in one if name.endswith(".glb")]
    manifest = yaml.safe_load((packs[1] / "manifest.yaml").read_text(encoding="utf-8"))
    leaves = sum(1 for name in tiles if ".20." in name)  # tiles/<anchor>/<cell>.<lod>.<hash>.glb
    assert leaves >= 4 and len(tiles) > leaves  # more jobs than one, at every stage
    assert manifest["reconstruction"]["surface"]["statistics"]["filled_triangles"] > 0


def test_the_worker_count_isnt_recorded(builds):
    _, packs = builds
    text = (packs[8] / "manifest.yaml").read_text(encoding="utf-8")
    assert "threads" not in text and "workers" not in text


def test_rebuilding_from_a_clean_directory_gives_the_same_manifest_hash(builds, capsys):
    root, packs = builds
    again = root / "again" / "long_street"
    capsys.readouterr()
    assert cli.main(["build", str(root / "street.yaml"), "--output", str(again), "--threads", "3"]) == 0
    printed = capsys.readouterr().out.strip().splitlines()[-1]
    manifest_hash = xxhash.xxh3_64_hexdigest((packs[1] / "manifest.yaml").read_bytes())
    assert printed.endswith(f"manifest hash {manifest_hash}")
    assert files_of(again) == files_of(packs[1])


def test_rebuilding_over_an_old_pack_removes_its_stale_tiles(builds):
    root, packs = builds
    stale = next((packs[8] / "tiles").rglob("*.glb")).parent / "stale.glb"
    stale.write_bytes(b"not a tile")
    (packs[8] / "index.bin").write_bytes(b"old")
    assert cli.main(["build", str(root / "street.yaml"), "--output", str(packs[8]), "--threads", "2"]) == 0
    assert not stale.exists()
    assert files_of(packs[8]) == files_of(packs[1])


def test_a_worker_count_under_one_is_refused(builds):
    root, _ = builds
    assert cli.main(["build", str(root / "street.yaml"), "--output", str(root / "none" / "w"), "--threads", "0"]) == 1


# --- the pieces


def _square_sum(a: int, b: np.ndarray) -> tuple[int, float]:
    return a, float(np.sum(b * b))


def test_the_pool_returns_results_in_the_jobs_order():
    jobs = [(i, np.arange(i, dtype=np.float64)) for i in range(23)]
    serial = TilePool(1).map(_square_sum, jobs)
    with TilePool(4) as pool:
        assert pool.map(_square_sum, jobs) == serial
    assert [a for a, _ in serial] == list(range(23))
    with pytest.raises(ValueError):
        TilePool(0)


def test_native_libraries_are_held_to_one_thread():
    import os

    assert all(os.environ.get(name) == "1" for name in NATIVE_THREAD_VARIABLES)


def test_cropped_seen_cells_count_the_same_inside_their_box():
    rng = np.random.default_rng(7)
    sweeps = [rng.uniform(-10.0, 10.0, (2000, 3)) for _ in range(5)]
    seen = seen_counts(sweeps, 0.6)
    low, high = np.array([-2.0, -3.0, -10.0]), np.array([4.0, 1.5, 10.0])
    cropped = seen.within(low, high)
    assert len(cropped.keys) < len(seen.keys)
    inside = rng.uniform(low, high, (5000, 3))
    assert np.array_equal(cropped.count(inside), seen.count(inside))
    with pytest.raises(ValueError):
        cropped.count(np.array([[8.0, 0.0, 0.0]]))
    assert isinstance(cropped, SeenCells)
