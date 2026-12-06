"""Classes, reflectivity, LODs and the pack writer (task 18.7, 04b §8.2, §8.3, §6.2, 04a §5, §6)."""

import datetime
from pathlib import Path

import numpy as np
import pytest
import xxhash
import yaml

from avis_world import cli
from avis_world.class_table import load_class_table
from avis_world.geo import CellId, Geodetic
from avis_world.gltf_writer import read_glb
from avis_world.lod import EAST, LOD_LEVELS, WEST, build_lods, from_leaf
from avis_world.mesh import FILLED, TileMesh
from avis_world.pack import cell_name, read_actors, read_index, write_pack
from avis_world.plan import load_configuration, make_plan
from avis_world.reflectivity import IntensityModel, Returns, face_reflectivity
from avis_world.semantics import classify_tile, fill_classes_from_neighbours, vote
from avis_world.stages import BuildContext
from avis_world.sun import sun_position
from avis_world.surface import SurfaceSettings, build_surface, oriented_weights
from avis_world.tiling import edge_neighbour, tile_frame
from scenes import CAR, ROAD, Scene, box, pose, write_scene

SIDEWALK, KERB, WALL, VEGETATION, PERSON = 3, 4, 11, 30, 48
TABLE = load_class_table()
SPACING = 0.05
PARKED = (8.0, -2.5)  # the parked car's centre; nothing was recorded under it


def grid(xs, ys):
    a, b = np.meshgrid(xs, ys)
    return a.ravel(), b.ravel()


def street_scene() -> Scene:
    """A road, a kerb, a sidewalk and a wall along a 10 m drive east; a parked car and one driving past."""
    xs = np.arange(-4.0, 16.0, SPACING)
    x, y = grid(xs, np.arange(-4.0, 2.0, SPACING))
    road = np.column_stack([x, y, np.zeros(len(x))])
    road = road[~((np.abs(road[:, 0] - PARKED[0]) < 2.25) & (np.abs(road[:, 1] - PARKED[1]) < 0.95))]
    x, y = grid(xs, np.arange(2.0, 4.0, SPACING))
    sidewalk = np.column_stack([x, y, np.full(len(x), 0.15)])
    x, z = grid(xs, np.arange(0.025, 0.15, SPACING))
    kerb = np.column_stack([x, np.full(len(x), 2.0), z])
    x, z = grid(xs, np.arange(0.15, 3.0, SPACING))
    wall = np.column_stack([x, np.full(len(x), 4.0), z])
    x, y = grid(np.arange(PARKED[0] - 2.2, PARKED[0] + 2.2, 0.1), np.arange(PARKED[1] - 0.9, PARKED[1] + 0.9, 0.1))
    roof = np.column_stack([x, y, np.full(len(x), 1.5)])  # the parked car's roof: removed by its box
    fused = np.vstack([road, sidewalk, kerb, wall, roof])
    classes = np.concatenate([np.full(len(road), ROAD), np.full(len(sidewalk), SIDEWALK), np.full(len(kerb), KERB),
                              np.full(len(wall), WALL), np.full(len(roof), CAR)]).astype(np.uint8)

    normals = np.vstack([np.tile([0.0, 0.0, 1.0], (len(road) + len(sidewalk), 1)),
                         np.tile([0.0, -1.0, 0.0], (len(kerb) + len(wall), 1)), np.tile([0.0, 0.0, 1.0], (len(roof), 1))])
    scene = Scene(frames=10, positions=[(float(f), 0.0, 0.0) for f in range(10)], fused=(fused, classes, normals))
    scene.objects = [box(1, (PARKED[0], PARKED[1], 0.8)), box(2, (0.0, -3.0, 0.8), dynamic=True)]
    scene.tracks = {2: {frame: pose((0.5 * frame, -3.0, 0.8)) for frame in range(10)}}
    static = np.vstack([road, sidewalk, kerb, wall])
    for frame in range(10):
        near = np.abs(static[:, 0] - frame) < 9.0
        scene.sweeps[frame] = static[near][frame % 3::3]
    return scene


CONFIGURATION = {
    "avis_pipeline": 1, "name": "test_street", "source": {"pack": "street"}, "rig": {"lidars": ["velodyne"]},
    "world": {"name": "Test street", "licence": "CC0-1.0"},
    "stages": {"deskew": {"point_time": "instantaneous"}, "dynamic_removal": {"methods": ["boxes", "free_space"]},
               "surface": {"voxel": {"near": 0.1, "middle": 0.12, "far": 0.2}}, "appearance": {"textures": False}},
}


@pytest.fixture(scope="module")
def street(tmp_path_factory):
    root = tmp_path_factory.mktemp("street")
    write_scene(root / "street", street_scene())
    (root / "street.yaml").write_text(yaml.safe_dump(CONFIGURATION), encoding="utf-8")
    plan = make_plan(load_configuration(root / "street.yaml"))
    assert not plan.errors and not plan.pending, plan.errors
    context = BuildContext(recording=plan.recording, plan=plan, output=root / "test_street")
    for stage in plan.stages:
        if not stage.skipped:
            stage.make().run(context)
    summary = write_pack(context, root / "test_street")
    return root, context, summary


def pack_of(street) -> Path:
    return street[0] / "test_street"


def manifest_of(street) -> dict:
    return yaml.safe_load((pack_of(street) / "manifest.yaml").read_text(encoding="utf-8"))


# --- the pack read back


def test_the_index_names_every_tile_file_by_its_hash(street):
    pack = pack_of(street)
    entries = read_index(pack / "index.bin")
    keys = [(entry["tile"].value, entry["lod"], entry["cell_version"]) for entry in entries]
    assert keys == sorted(keys) and len(set(keys)) == len(keys)
    assert {entry["lod"] for entry in entries} == {17, 18, 19, 20}
    files = {path.relative_to(pack).as_posix() for path in (pack / "tiles").rglob("*.glb")}
    assert len(files) == len(entries)
    for entry in entries:
        tile, anchor = entry["tile"], entry["anchor"]
        assert tile.level == entry["lod"] and anchor == tile.ancestor(16) and entry["cell_version"] == 1
        name = f"tiles/{cell_name(anchor)}/{cell_name(tile)}.{tile.level}.{entry['gltf_hash']:016x}.glb"
        assert name in files and xxhash.xxh3_64_intdigest((pack / name).read_bytes()) == entry["gltf_hash"]
        assert np.array_equal(entry["origin"], tile_frame(tile).origin)
        glb = read_glb((pack / name).read_bytes())
        assert np.allclose([entry["min_x"], entry["min_y"], entry["min_z"]], glb["vertices"].min(axis=0))
        assert (entry["source_drive"], entry["texture_count"], entry["kind"], entry["asset_hash"]) == (0, 0, 0, 0)


def test_a_leaf_tile_reads_back_field_by_field(street):
    _, context, _ = street
    pack = pack_of(street)
    entries = {(entry["tile"], entry["lod"]): entry for entry in read_index(pack / "index.bin")}
    for tile, mesh in context.results["surface"].tiles.items():
        entry = entries[(tile, 20)]
        glb = read_glb((pack / f"tiles/{cell_name(mesh.anchor)}/{cell_name(tile)}.20.{entry['gltf_hash']:016x}.glb").read_bytes())
        assert np.array_equal(glb["vertices"], mesh.vertices())
        assert np.array_equal(glb["triangles"], mesh.triangles)
        assert np.array_equal(glb["class"], mesh.classes) and np.array_equal(glb["reflectivity"], mesh.reflectivity)
        assert np.array_equal(glb["flags"], mesh.flags) and not glb["material"].any()
        assert np.allclose(np.linalg.norm(glb["normals"], axis=1), 1.0, atol=1e-6)
        document = glb["document"]
        assert document["extensionsUsed"] == ["AVIS_face_attributes"] and "extensionsRequired" not in document
        # glTF y up: the stored y is the anchor frame's z
        assert np.allclose(glb["vertices"][:, 2], mesh.vertices()[:, 2])


def test_the_manifest(street):
    _, context, summary = street
    manifest = manifest_of(street)
    entries = read_index(pack_of(street) / "index.bin")
    assert manifest["format_version"] == {"major": 1, "minor": 0}
    assert manifest["world_id"] == "test_street" and manifest["name"] == "Test street" and manifest["licence"] == "CC0-1.0"
    assert manifest["datum"] == {"realisation": "itrf2020", "epoch": 2020.0}
    (drive,) = manifest["drives"]
    assert drive["main"] is True and drive["recording_id"] == "street" and drive["epoch"] == pytest.approx(2020.7)
    trajectory = context.results["trajectory"]
    assert drive["time_window"] == {"start_ns": int(trajectory.times_ns[0]), "end_ns": int(trajectory.times_ns[-1])}
    assert 0.0 <= drive["sun"]["azimuth_deg"] < 360.0 and -90.0 <= drive["sun"]["elevation_deg"] <= 90.0
    assert manifest["cell_versions"] == {str(anchor): 1 for anchor in sorted({e["anchor"] for e in entries})}
    assert manifest["capabilities"] == ["recorded_actors", "reflectivity", "semantics", "stationary_actors"]
    assert manifest["class_table_version"] == TABLE.version
    reconstruction = manifest["reconstruction"]
    assert {"surface", "semantics", "reflectivity", "dynamic_removal", "lods"} <= set(reconstruction)
    assert reconstruction["surface"]["voxel_m"] == {"near": 0.1, "middle": 0.12, "far": 0.2}
    leaves = {str(e["tile"]) for e in entries if e["lod"] == 20}
    assert {quality["tile"] for quality in manifest["tile_quality"]} == leaves
    for quality in manifest["tile_quality"]:
        assert 0.0 < quality["coverage"] <= 1.0 and quality["pose_quality"] == 1.0 and quality["absolute_accuracy_m"] == 0.0
    tool = manifest["tool"]
    assert tool["version"] == "0.1.0" and all(len(tool[key]) == 16 for key in ("configuration_hash", "lock_hash"))
    assert summary["manifest_hash"] == xxhash.xxh3_64_hexdigest((pack_of(street) / "manifest.yaml").read_bytes())


def test_actors_read_back_with_their_height_offsets(street):
    _, context, _ = street
    actors = context.results["actors"]
    written = read_actors(pack_of(street) / "actors.bin")
    assert [a["track_id"] for a in written["recorded"]] == [2] and [a["track_id"] for a in written["stationary"]] == [1]
    (moving,) = written["recorded"]
    assert moving["class"] == CAR and moving["anchor"] == actors.recorded[0].anchor
    assert [s[0] for s in moving["samples"]] == [s.time_ns for s in actors.recorded[0].samples]
    assert np.array_equal(np.array([s[1:4] for s in moving["samples"]]), np.array([s.position for s in actors.recorded[0].samples]))
    (parked,) = written["stationary"]
    assert parked["class"] == CAR and np.array_equal(parked["position"], actors.stationary[0].position)
    assert parked["extent"] == pytest.approx((4.5, 1.9, 1.6))
    # Both boxes stand on the road (bottom at 0): the parked one over the filled hole
    for actor in (moving, parked):
        assert abs(actor["height_offset"]) < 0.03 and actor["flags"] == 0


def test_routes_read_back_exactly(street):
    _, context, _ = street
    routes = yaml.safe_load((pack_of(street) / "routes.yaml").read_text(encoding="utf-8"))
    assert routes["format_version"] == {"major": 1, "minor": 0}
    (route,) = routes["routes"]
    expected = context.results["routes"][0]
    assert route["name"] == "recorded_drive" and route["anchor"] == str(expected.anchor)
    assert np.array_equal(np.array(route["points"]), expected.points)
    assert np.array_equal(np.array(route["speed_hints_mps"]), expected.speed_hints_mps)
    assert [p["time_ns"] for p in route["timed"]] == [p.time_ns for p in expected.timed]
    assert [tuple(p["orientation"]) for p in route["timed"]] == [tuple(p.orientation) for p in expected.timed]
    assert routes["spawns"] == [{"name": "start", "on_route": "recorded_drive", "at_m": 0.0}]


def test_faces_take_the_classes_of_their_points(street):
    _, context, _ = street
    working = context.results["trajectory"]
    found = {ROAD: [], SIDEWALK: [], WALL: []}
    fills = []
    for mesh in context.results["surface"].tiles.values():
        assert mesh.anchor == working.anchor
        geo = working.geo_to_working.inverse().apply(mesh.positions[mesh.triangles].mean(axis=1))
        filled = (mesh.flags & FILLED) > 0
        along = (geo[:, 0] > -3.0) & (geo[:, 0] < 15.0)
        regions = {ROAD: along & (geo[:, 1] < 1.5) & (geo[:, 1] > -3.5) & ~filled,
                   SIDEWALK: along & (geo[:, 1] > 2.3) & (geo[:, 1] < 3.7),
                   WALL: along & (np.abs(geo[:, 1] - 4.0) < 0.15) & (geo[:, 2] > 0.5) & (geo[:, 2] < 2.5)}
        for value, region in regions.items():
            found[value].append(mesh.classes[region])
        fills.append((mesh.classes[filled], geo[filled]))
    for value, classes in found.items():
        classes = np.concatenate(classes)
        assert len(classes) > 50 and np.mean(classes == value) > 0.99, value
    # The hole under the parked car: filled, flagged, road (other small fills, at the street's ends, take
    # their own surroundings' class)
    classes = np.concatenate([f[0] for f in fills])
    where = np.vstack([f[1] for f in fills])
    under = (np.abs(where[:, 0] - PARKED[0]) < 2.6) & (np.abs(where[:, 1] - PARKED[1]) < 1.3)
    assert under.sum() > 20 and np.all(classes[under] == ROAD)
    area = sum(0.5 * np.linalg.norm(np.cross(*(m.positions[m.triangles[:, i]] - m.positions[m.triangles[:, 0]]
                                                for i in (1, 2))), axis=1)[(m.flags & FILLED) > 0].sum()
               for m in context.results["surface"].tiles.values())
    assert 6.0 < area < 4.5 * 1.9 + 0.5


def test_faces_near_the_drive_have_measured_reflectivity(street):
    _, context, _ = street
    statistics = context.settings["reflectivity"]["statistics"]
    assert statistics["measured_faces"] > 0 and statistics["default_faces"] > 0
    assert context.settings["reflectivity"]["models"]["velodyne"]["range_exponent"] == 0.0


def test_every_lod_has_a_mesh_and_meets_its_budget(street):
    _, context, _ = street
    full = sum(len(m.triangles) for m in context.results["surface"].tiles.values())
    lods = context.settings["pack"]["lods"]
    for level, budget in ((19, 0.25), (18, 0.06), (17, 0.02)):
        assert 0 < lods[str(level)]["triangles"] <= round(budget * full) + 2


def test_the_command_line_writes_the_same_files(street, tmp_path):
    root, _, _ = street
    assert cli.main(["build", str(root / "street.yaml"), "--output", str(tmp_path / "again")]) == 0
    first, second = pack_of(street), tmp_path / "again"
    names = sorted(path.relative_to(first).as_posix() for path in first.rglob("*") if path.is_file())
    assert names == sorted(path.relative_to(second).as_posix() for path in second.rglob("*") if path.is_file())
    for name in names:
        if name != "manifest.yaml":
            assert (first / name).read_bytes() == (second / name).read_bytes(), name
    differing = [(a, b) for a, b in zip((first / "manifest.yaml").read_text().splitlines(),
                                        (second / "manifest.yaml").read_text().splitlines()) if a != b]
    assert differing == [("world_id: test_street", "world_id: again")]


# --- the rules on hand-made inputs


def test_the_vote_follows_the_rules():
    centre = np.zeros((1, 3))
    points = np.array([[0.01, 0.0, 0.0], [0.0, 0.01, 0.0], [0.0, 0.0, 0.01], [0.02, 0.0, 0.0]])
    # A tie between road and wall goes to the obstacle class
    classes, report = vote(centre, 0.1, points[:2], np.array([ROAD, WALL]), np.ones(2), TABLE)
    assert classes[0] == WALL and report.ties == 1
    # A winner under half the votes is unknown
    classes, _ = vote(centre, 0.1, points[:3], np.array([ROAD, WALL, VEGETATION]), np.array([0.4, 0.3, 0.3]), TABLE)
    assert classes[0] == 0
    # Weights decide, movable classes don't vote, nothing within a voxel is unknown
    classes, _ = vote(centre, 0.1, points, np.array([ROAD, WALL, PERSON, PERSON]), np.array([0.6, 0.4, 5.0, 5.0]), TABLE)
    assert classes[0] == ROAD
    classes, _ = vote(centre + 1.0, 0.1, points[:2], np.array([ROAD, WALL]), np.ones(2), TABLE)
    assert classes[0] == 0


def test_a_face_past_its_points_takes_the_vote_within_the_tsdfs_reach():
    # small_mesh's voxel is 0.1 m: face 0 has road 0.05 m away, face 1 only a sidewalk point 0.3 m away
    mesh = small_mesh()
    o = mesh.frame.origin
    points = o + np.array([[2 / 3 + 0.05, 1 / 3, 0.0], [1 / 3 - 0.3, 2 / 3, 0.0], [2 / 3 + 0.08, 1 / 3, 0.0]])
    statistics = classify_tile(mesh, points, np.array([ROAD, SIDEWALK, SIDEWALK]), np.array([1.0, 1.0, 0.5]),
                               np.zeros((0, 3)), TABLE)
    assert mesh.classes.tolist() == [ROAD, SIDEWALK]
    assert statistics["voted"] == 2 and statistics["unknown"] == 0
    # Beyond the reach (4 voxels) it stays unknown, so the geometric fallback decides
    points[1] = o + [1 / 3 - 0.45, 2 / 3, 0.0]
    classify_tile(mesh, points, np.array([ROAD, SIDEWALK, SIDEWALK]), np.array([1.0, 1.0, 0.5]), np.zeros((0, 3)), TABLE)
    assert mesh.classes[0] == ROAD and mesh.classes[1] != SIDEWALK


def test_filled_faces_take_their_neighbours_class():
    # A strip of quads: 0–1 road, 2–5 filled, 6–7 sidewalk (two triangles per quad)
    top, bottom = np.arange(5), np.arange(5, 10)
    triangles = np.array([t for i in range(4) for t in ((bottom[i], bottom[i + 1], top[i + 1]), (bottom[i], top[i + 1], top[i]))])
    classes = np.array([ROAD, ROAD, 0, 0, 0, 0, SIDEWALK, SIDEWALK], dtype=np.uint8)
    filled = np.array([False, False, True, True, True, True, False, False])
    result = fill_classes_from_neighbours(triangles, classes, filled)
    assert result.tolist() == [ROAD, ROAD, ROAD, ROAD, SIDEWALK, SIDEWALK, SIDEWALK, SIDEWALK]


def small_mesh() -> TileMesh:
    tile = CellId.containing(Geodetic(49.0, 8.4, 0.0), 20)
    frame = tile_frame(tile)
    o = frame.origin
    positions = np.array([o, o + [1, 0, 0], o + [1, 1, 0], o + [0, 1, 0]], dtype=np.float64)
    mesh = TileMesh(frame, 0.1, "near", positions, np.array([[0, 1, 2], [0, 2, 3]]), np.zeros(2, np.uint8))
    mesh.classes = np.array([ROAD, ROAD], dtype=np.uint8)
    return mesh


def test_a_face_with_four_returns_takes_its_class_default_and_one_with_five_the_median():
    mesh = small_mesh()
    o = mesh.frame.origin
    first = o + np.array([[0.7, 0.3, 0.0]] * 4)  # face 0's centroid is at (2/3, 1/3)
    second = o + np.array([[0.3, 0.7, 0.0]] * 5)  # face 1's at (1/3, 2/3)
    points = np.vstack([first, second])
    origins = points + [0.0, 0.0, 10.0]  # straight down: cos θ = 1
    intensity = np.array([0.9, 0.9, 0.9, 0.9, 0.1, 0.5, 0.3, 0.2, 0.4])
    returns = Returns(points, origins, intensity, np.ones(9), np.zeros(9))
    statistics = face_reflectivity(mesh, returns, TABLE)
    assert mesh.reflectivity.tolist() == [round(0.10 * 255), round(0.3 * 255)]
    assert statistics == {"measured_faces": 1, "default_faces": 1}
    # With range compensation (p = 2) and a ring gain of 2, the same returns are corrected
    returns = Returns(points, origins, intensity / 100.0, np.full(9, 0.5), np.full(9, 2.0))
    face_reflectivity(mesh, returns, TABLE)
    assert mesh.reflectivity[1] == round(0.6 * 255)


def test_returns_near_no_face_leave_every_face_its_class_default():
    # Found on KITTI-360 (task 18.10): a tile whose returns all lie farther than the radius from its faces
    mesh = small_mesh()
    points = mesh.frame.origin + np.array([[50.0, 50.0, 0.0]] * 6)
    returns = Returns(points, points + [0.0, 0.0, 10.0], np.full(6, 0.9), np.ones(6), np.zeros(6))
    assert face_reflectivity(mesh, returns, TABLE) == {"measured_faces": 0, "default_faces": 2}
    assert mesh.reflectivity.tolist() == [round(0.10 * 255)] * 2


def test_the_intensity_model_comes_from_the_rig():
    assert IntensityModel.from_properties({"intensity_model": "reflectance in [0, 1]"}).range_exponent == 0.0
    assert IntensityModel.from_properties({"intensity_model": "raw counts"}).range_exponent == 2.0
    model = IntensityModel.from_properties({"range_exponent": 1.5, "ring_gains": [1.0, 2.0]})
    assert model.range_exponent == 1.5 and model.gain(np.array([0, 1, 5]), 3).tolist() == [1.0, 2.0, 2.0]


def test_the_geometric_fallback():
    mesh = small_mesh()
    mesh.classes = None
    trajectory = mesh.frame.origin + np.array([[0.0, -5.0, 0.0]])
    classify_tile(mesh, None, None, None, trajectory, TABLE)
    assert mesh.classes.tolist() == [ROAD, ROAD]  # flat, low and near: the drivable surface
    mesh.classes = None
    classify_tile(mesh, None, None, None, trajectory + [0.0, 0.0, -5.0], TABLE)  # 5 m above the drive: a roof
    assert mesh.classes.tolist() == [TABLE.id_of("other_static_object")] * 2


def test_the_sun_at_noon_in_karlsruhe():
    noon = int(datetime.datetime(2024, 6, 21, 11, 26, tzinfo=datetime.timezone.utc).timestamp() * 1e9)
    azimuth, elevation = sun_position(noon, 49.0, 8.4)
    assert azimuth == pytest.approx(180.0, abs=2.0) and elevation == pytest.approx(64.4, abs=0.3)
    night = int(datetime.datetime(2024, 6, 21, 23, 26, tzinfo=datetime.timezone.utc).timestamp() * 1e9)
    assert sun_position(night, 49.0, 8.4)[1] < -10.0


# --- LODs of neighbours across LOD borders


def test_every_lod_of_two_neighbouring_tiles_shares_the_border_vertices_of_full_detail():
    start = CellId.containing(Geodetic(49.0, 8.4, 0.0), 20)
    west = CellId.from_xyz(20, start.x - start.x % 16 + 7, start.y)  # the last column of its level-17 cell
    east = edge_neighbour(west, "east")
    assert west.ancestor(16) == east.ancestor(16) and west.ancestor(17) != east.ancestor(17)
    frame = tile_frame(west)
    border_x = float(frame.corners[1:3, 0].mean())
    centre_y = float(frame.corners[:, 1].mean())
    xs = np.arange(border_x - 10.0, border_x + 10.0, 0.06)
    x, y = grid(xs, np.arange(centre_y - 3.0, centre_y + 3.0, 0.06))
    road = np.column_stack([x, y, 0.02 * np.sin(x)])
    x, z = grid(xs, np.arange(0.0, 2.5, 0.06))
    wall = np.column_stack([x, np.full(len(x), centre_y + 3.0), z])
    points = np.vstack([road, wall])
    normals = np.vstack([np.tile([0, 0, 1.0], (len(road), 1)), np.tile([0, -1.0, 0], (len(wall), 1))])
    trajectory = np.column_stack([xs[::20], np.full(len(xs[::20]), centre_y), np.zeros(len(xs[::20]))])
    normals, weights = oriented_weights(points, normals, trajectory + [0, 0, 1.8])
    settings = SurfaceSettings(voxel={"near": 0.12, "middle": 0.12, "far": 0.2})
    surface = build_surface(points, normals, weights, [points[0::2], points[1::2]], trajectory, west.ancestor(16), settings)
    for mesh in surface.tiles.values():
        classes = np.where(mesh.positions[mesh.triangles].mean(axis=1)[:, 2] > 0.3, WALL, ROAD).astype(np.uint8)
        mesh.classes, mesh.reflectivity = classes, np.zeros(len(classes), np.uint8)
    lods, _ = build_lods(surface.tiles)

    def rows(points):
        return {tuple(p) for p in points}

    full = rows(from_leaf(surface.tiles[west]).positions[from_leaf(surface.tiles[west]).sides & EAST > 0])
    assert full == rows(from_leaf(surface.tiles[east]).positions[from_leaf(surface.tiles[east]).sides & WEST > 0])
    assert len(full) > 20
    for level in LOD_LEVELS:
        left, right = lods[west.ancestor(level)], lods[east.ancestor(level)]
        assert len(left.triangles) < len(from_leaf(surface.tiles[west]).triangles)
        assert rows(left.positions[left.sides & EAST > 0]) == full
        assert rows(right.positions[right.sides & WEST > 0]) == full
