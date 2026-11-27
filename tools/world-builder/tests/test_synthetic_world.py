"""The synthetic test world (task 18.9, 13 §6): checked in at ``tests/data/worlds/synthetic/``.

``scripts/make_synthetic_world.py`` writes it; these tests read it back and check that regenerating it
gives the same bytes.
"""

import math

import numpy as np
import pytest
import xxhash
import yaml

from avis_world.class_table import load_class_table
from avis_world.gltf_writer import read_glb
from avis_world.mesh import FILLED
from avis_world.pack import read_actors, read_index
from avis_world.tiling import edge_neighbour, tile_frame
import make_synthetic_world as synthetic

PACK = synthetic.DEFAULT_OUTPUT
TABLE = load_class_table()
H_UP, H_DOWN = 2.0, 5.0  # the ground rule's ray (02a §5, D-222)


@pytest.fixture(scope="module")
def tiles():
    """Every tile and LOD read back: (index entry, glb arrays with anchor-frame positions)."""
    result = []
    for entry in read_index(PACK / "index.bin"):
        (path,) = list((PACK / "tiles").rglob(f"*.{entry['lod']}.{entry['gltf_hash']:016x}.glb"))
        data = path.read_bytes()
        assert xxhash.xxh3_64_intdigest(data) == entry["gltf_hash"]
        mesh = read_glb(data)
        mesh["positions"] = mesh["vertices"].astype(np.float64) + entry["origin"]
        result.append((entry, mesh))
    return result


def leaves(tiles):
    return {entry["tile"]: mesh for entry, mesh in tiles if entry["lod"] == 20}


def local(point):
    """A point in the cell's local coordinates (x east, y north, height above the road) → the anchor frame."""
    frame = tile_frame(synthetic.CellId.containing(synthetic.PLACE, 19))
    return frame.origin + np.array([0.0, 0.0, synthetic.GROUND_HEIGHT_M]) + np.asarray(point, dtype=np.float64)


def ground(tiles, point):
    """The ground rule on the leaf tiles: the first ground face below ``H_UP`` above the point, within
    ``H_DOWN`` below it; its height (local) and class, or None for ``no_ground``."""
    origin = local(point)
    best = None
    for mesh in leaves(tiles).values():
        corners = mesh["positions"][mesh["triangles"]]
        is_ground = np.array([TABLE.find(int(c)).ground for c in mesh["class"]])
        a, b, c = corners[:, 0], corners[:, 1], corners[:, 2]
        v0, v1, v2 = b[:, :2] - a[:, :2], c[:, :2] - a[:, :2], origin[:2] - a[:, :2]
        d = v0[:, 0] * v1[:, 1] - v0[:, 1] * v1[:, 0]
        with np.errstate(divide="ignore", invalid="ignore"):
            s = (v2[:, 0] * v1[:, 1] - v2[:, 1] * v1[:, 0]) / d
            t = (v0[:, 0] * v2[:, 1] - v0[:, 1] * v2[:, 0]) / d
            hit = is_ground & (np.abs(d) > 1e-12) & (s >= 0) & (t >= 0) & (s + t <= 1)
        z = a[hit, 2] + s[hit] * (b[hit, 2] - a[hit, 2]) + t[hit] * (c[hit, 2] - a[hit, 2])
        within = (z <= origin[2] + H_UP) & (z >= origin[2] - H_DOWN)
        for height, class_id in zip(z[within], mesh["class"][hit][within]):
            if best is None or height > best[0]:
                best = (float(height), int(class_id))
    if best is None:
        return None
    return best[0] - local((0.0, 0.0, 0.0))[2], best[1]


def test_regenerating_the_pack_gives_the_same_bytes():
    assert synthetic.main(["--check"]) == 0


def test_the_pack_is_small_and_lists_its_capabilities():
    size = sum(path.stat().st_size for path in PACK.rglob("*") if path.is_file())
    assert size < 5_000_000
    manifest = yaml.safe_load((PACK / "manifest.yaml").read_text(encoding="utf-8"))
    assert manifest["world_id"] == "synthetic" and manifest["licence"] == "CC0-1.0"
    assert manifest["capabilities"] == ["recorded_actors", "reflectivity", "semantics", "stationary_actors"]
    assert len(manifest["cell_versions"]) == 1
    assert {quality["tile"] for quality in manifest["tile_quality"]} == {str(t) for t in
                                                                       synthetic.CellId.containing(synthetic.PLACE, 19).children()}


def test_four_leaf_tiles_in_one_anchor_and_every_lod(tiles):
    cell = synthetic.CellId.containing(synthetic.PLACE, 19)
    assert set(leaves(tiles)) == set(cell.children())
    assert sorted(entry["lod"] for entry, _ in tiles) == [17, 18, 19, 20, 20, 20, 20]
    assert len({entry["anchor"] for entry, _ in tiles}) == 1
    for entry, mesh in tiles:
        n = len(mesh["triangles"])
        assert n and len(mesh["class"]) == n and len(mesh["reflectivity"]) == n and len(mesh["flags"]) == n
        assert entry["tile"].ancestor(19) == cell if entry["lod"] == 20 else entry["tile"] == cell.ancestor(entry["lod"])


def test_every_face_has_a_class_and_a_reflectivity(tiles):
    classes = set()
    for _, mesh in leaves(tiles).items():
        classes |= set(mesh["class"].tolist())
        assert TABLE.id_of("unknown") not in mesh["class"]
        assert np.all(mesh["reflectivity"] > 0)
    assert classes == {TABLE.id_of(name) for name in ("road", "kerb", "sidewalk", "terrain", "wall", "building", "bridge")}
    line = np.concatenate([m["reflectivity"][m["reflectivity"] == round(0.65 * 255)] for m in leaves(tiles).values()])
    assert len(line) > 0  # the centre line


def test_the_borders_of_neighbouring_tiles_are_welded(tiles):
    meshes = leaves(tiles)
    pairs = 0
    for tile, mesh in meshes.items():
        frame = tile_frame(tile)
        for side, name in ((1, "east"), (3, "south")):
            neighbour = edge_neighbour(tile, name)
            if neighbour not in meshes:
                continue
            plane = frame.planes[side]
            mine = mesh["positions"][np.abs(plane.distance(mesh["positions"])) < 1e-4]
            other = meshes[neighbour]["positions"]
            theirs = other[np.abs(plane.distance(other)) < 1e-4]
            assert len(mine) > 10 and len(mine) == len(theirs)
            assert np.abs(np.sort(mine, axis=0) - np.sort(theirs, axis=0)).max() < 1e-4
            pairs += 1
    assert pairs == 4


def test_the_ground_rule_under_the_bridge_and_in_the_hole(tiles):
    road, deck_x = TABLE.id_of("road"), 0.5 * (synthetic.DECK_X[0] + synthetic.DECK_X[1])
    height, class_id = ground(tiles, (deck_x, -1.5, 0.3))  # under the deck: the road
    assert abs(height) < 1e-3 and class_id == road
    height, class_id = ground(tiles, (deck_x, -1.5, synthetic.DECK_Z[1] + 0.3))  # on the deck: drivable, 5 m up
    assert abs(height - synthetic.DECK_Z[1]) < 1e-3 and class_id == road
    hole = (sum(synthetic.HOLE_X) / 2, sum(synthetic.HOLE_Y) / 2, synthetic.KERB_HEIGHT)
    assert ground(tiles, hole) is None  # no_ground
    height, class_id = ground(tiles, (hole[0], hole[1] - 2.0, synthetic.KERB_HEIGHT))
    assert abs(height - synthetic.KERB_HEIGHT) < 1e-3 and class_id == TABLE.id_of("terrain")
    height, class_id = ground(tiles, (0.0, 7.0, 0.5))
    assert abs(height - synthetic.KERB_HEIGHT) < 1e-3 and class_id == TABLE.id_of("sidewalk")


def test_the_road_under_the_parked_car_is_flagged_filled(tiles):
    filled = 0
    for mesh in leaves(tiles).values():
        flagged = (mesh["flags"] & FILLED) > 0
        assert np.all(mesh["class"][flagged] == TABLE.id_of("road"))
        centroids = mesh["positions"][mesh["triangles"][flagged]].mean(axis=1) - local((0.0, 0.0, 0.0))
        assert np.all(np.abs(centroids[:, 0] - synthetic.PARKED[0]) < 2.0)
        filled += int(flagged.sum())
    assert filled > 0


def test_actors_routes_and_spawns():
    actors = read_actors(PACK / "actors.bin")
    recorded = {actor["track_id"]: actor for actor in actors["recorded"]}
    assert set(recorded) == {1, 2} and [a["track_id"] for a in actors["stationary"]] == [3]
    assert recorded[2]["class"] == TABLE.id_of("person")
    crossing = np.array([sample[1:4] for sample in recorded[2]["samples"]]) - local((0.0, 0.0, 0.0))
    assert crossing[0, 1] > synthetic.ROAD_HALF_WIDTH and crossing[-1, 1] < -synthetic.ROAD_HALF_WIDTH
    for actor in actors["recorded"] + actors["stationary"]:
        assert abs(actor["height_offset"]) < 1e-3 and actor["flags"] == 0
    times = [sample[0] for sample in recorded[1]["samples"]]
    assert np.all(np.diff(times) == 100_000_000)

    routes = yaml.safe_load((PACK / "routes.yaml").read_text(encoding="utf-8"))
    (route,) = routes["routes"]
    assert route["name"] == "recorded_drive" and len(route["timed"]) > 2 and len(route["speed_hints_mps"]) == len(route["points"])
    assert np.all(np.diff([pose["time_ns"] for pose in route["timed"]]) == 100_000_000)
    spawns = {spawn["name"]: spawn for spawn in routes["spawns"]}
    assert set(spawns) == {"start", "under_bridge"}
    assert spawns["start"]["on_route"] == "recorded_drive"
    under = np.array(spawns["under_bridge"]["position"]) - local((0.0, 0.0, 0.0))
    assert synthetic.DECK_X[0] < under[0] < synthetic.DECK_X[1] and math.isclose(under[2], 0.0, abs_tol=1e-6)
