"""Surface reconstruction: TSDF per tile, tiling, holes (task 18.6, 04b §6, §7, 04a §3.5)."""

from pathlib import Path

import numpy as np
import pytest

from avis_world.geo import CellId, Geodetic, anchor_frame, cell_centre_geodetic, owning_tile, to_ecef
from avis_world.mesh import (
    FILLED, _edges, boundary_edges, boundary_loops, ear_clip, delaunay_flips, signed_area_xy, slopes_deg,
)
from avis_world.plan import make_plan, parse_configuration
from avis_world.stages import BuildContext
from avis_world.surface import SurfaceSettings, build_surface, oriented_weights
from avis_world.tiling import edge_neighbour, owned_tiles, tile_frame
from scenes import ROAD, Scene, write_scene

SPACING = 0.03
KERB_HEIGHT = 0.15
WALL_HEIGHT = 3.0
HOLE_SIDE = 1.4  # a 1.96 m² hole in the road
WINDOW_SIDE = 1.0  # a 1 m² hole in the wall

TILE_A = CellId.containing(Geodetic(49.0, 8.4, 0.0), 20)
TILE_B = edge_neighbour(TILE_A, "east")
WORKING = TILE_A.ancestor(16)


def grid(first: np.ndarray, second: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    a, b = np.meshgrid(first, second)
    return a.ravel(), b.ravel()


def street(trajectory_x: float | None = None):
    """A road with a kerb, a sidewalk and a wall behind it, running east across the border of tiles A and B.

    The road has a square hole in tile A, the wall a window in tile B. ``trajectory_x``: the drive runs
    north along this x on the road side (default: east along the road, through both tiles).
    Returns the points, normals, weights, two sweeps (every other point each), the trajectory, and the
    street's layout.
    """
    frame = tile_frame(TILE_A)
    border_x = float(frame.corners[1:3, 0].mean())
    kerb_y = float(frame.corners[:, 1].mean())
    xs = np.arange(border_x - 12.0, border_x + 12.0, SPACING)
    x, y = grid(xs, np.arange(kerb_y - 4.0, kerb_y, SPACING))
    road = np.column_stack([x, y, np.zeros(len(x))])
    hole_centre = (border_x - 6.0, kerb_y - 2.0)
    road = road[~((np.abs(road[:, 0] - hole_centre[0]) < HOLE_SIDE / 2) & (np.abs(road[:, 1] - hole_centre[1]) < HOLE_SIDE / 2))]
    x, y = grid(xs, np.arange(kerb_y, kerb_y + 3.0, SPACING))
    sidewalk = np.column_stack([x, y, np.full(len(x), KERB_HEIGHT)])
    x, z = grid(xs, np.arange(SPACING / 2, KERB_HEIGHT, SPACING))
    kerb = np.column_stack([x, np.full(len(x), kerb_y), z])
    x, z = grid(xs, np.arange(KERB_HEIGHT, WALL_HEIGHT, SPACING))
    wall = np.column_stack([x, np.full(len(x), kerb_y + 3.0), z])
    window_centre = (border_x + 6.0, 1.5)
    wall = wall[~((np.abs(wall[:, 0] - window_centre[0]) < WINDOW_SIDE / 2) & (np.abs(wall[:, 2] - window_centre[1]) < WINDOW_SIDE / 2))]
    points = np.vstack([road, sidewalk, kerb, wall])
    normals = np.vstack([np.tile([0.0, 0.0, 1.0], (len(road) + len(sidewalk), 1)),
                         np.tile([0.0, -1.0, 0.0], (len(kerb) + len(wall), 1))])
    if trajectory_x is None:
        along = np.arange(border_x - 12.0, border_x + 12.0, 1.0)
        trajectory = np.column_stack([along, np.full(len(along), kerb_y - 2.0), np.zeros(len(along))])
    else:
        along = np.linspace(kerb_y - 20.0, kerb_y - 1.0, 40)
        trajectory = np.column_stack([np.full(len(along), trajectory_x), along, np.zeros(len(along))])
    normals = -normals  # unoriented on purpose: the weights turn them towards the sensor
    normals, weights = oriented_weights(points, normals, trajectory + [0.0, 0.0, 1.8])
    layout = {"border_x": border_x, "kerb_y": kerb_y, "hole": hole_centre, "window": window_centre}
    return points, normals, weights, [points[0::2], points[1::2]], trajectory, layout


@pytest.fixture(scope="module")
def same_band():
    points, normals, weights, sweeps, trajectory, layout = street()
    return build_surface(points, normals, weights, sweeps, trajectory, WORKING), layout


@pytest.fixture(scope="module")
def band_seam():
    layout = street()[5]
    points, normals, weights, sweeps, trajectory, layout = street(trajectory_x=layout["border_x"] - 17.5)
    return build_surface(points, normals, weights, sweeps, trajectory, WORKING), layout


def sorted_rows(points: np.ndarray) -> np.ndarray:
    return points[np.lexsort(points.T[::-1])]


def border_points(mesh, side: str) -> np.ndarray:
    return sorted_rows(mesh.positions[mesh.border(("west", "east", "north", "south").index(side))])


def t_junctions(points: np.ndarray, mesh, side: str) -> int:
    """How many of ``points`` lie strictly inside one of the mesh's border edges on ``side``."""
    index = ("west", "east", "north", "south").index(side)
    on_plane = np.zeros(len(mesh.positions), dtype=bool)
    on_plane[mesh.border(index)] = True
    edges = _edges(mesh.triangles)[boundary_edges(mesh.triangles, len(mesh.positions))]
    edges = edges[on_plane[edges[:, 0]] & on_plane[edges[:, 1]]]
    start, end = mesh.positions[edges[:, 0]], mesh.positions[edges[:, 1]]
    direction = end - start
    count = 0
    for point in points:
        fraction = np.sum((point - start) * direction, axis=1) / np.sum(direction * direction, axis=1)
        distance = np.linalg.norm(start + np.clip(fraction, 0, 1)[:, None] * direction - point, axis=1)
        count += bool(np.any((distance < 1e-6) & (fraction > 1e-6) & (fraction < 1 - 1e-6)))
    return count


def centroids(mesh) -> np.ndarray:
    return mesh.positions[mesh.triangles].mean(axis=1)


def areas(mesh) -> np.ndarray:
    p, t = mesh.positions, mesh.triangles
    return 0.5 * np.linalg.norm(np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]]), axis=1)


# --- tiling


def test_the_two_tiles_share_an_anchor_and_own_their_points():
    assert TILE_A.ancestor(16) == TILE_B.ancestor(16) == WORKING
    rng = np.random.default_rng(3)
    frame = tile_frame(TILE_A)
    border_x = frame.corners[1:3, 0].mean()
    points = np.column_stack([rng.uniform(border_x - 30, border_x + 30, 300), rng.uniform(-40, 10, 300), rng.uniform(0, 5, 300)])
    # Points on the shared border plane itself belong to the east tile (the half-open rule)
    plane = frame.planes[1]
    on_border = points[:20] - plane.distance(points[:20])[:, None] * plane.normal
    points = np.vstack([points, on_border])
    owned = owned_tiles(points, WORKING)
    assert sum(len(indices) for indices in owned.values()) == len(points)
    for tile, indices in owned.items():
        for index in indices[::7]:
            assert owning_tile(points[index], WORKING) == tile
    assert all(owning_tile(point, WORKING) != TILE_A for point in on_border)


def test_tile_frames_are_in_their_anchor_frame():
    frame = tile_frame(TILE_A)
    origin_ecef = anchor_frame(WORKING).apply(frame.origin)
    assert np.allclose(origin_ecef, to_ecef(cell_centre_geodetic(TILE_A)), atol=1e-6)
    assert np.all(frame.inward(frame.origin) > 10.0)
    # Two tiles of one anchor see the shared edge's plane bit for bit
    east, west = tile_frame(TILE_A).planes[1], tile_frame(TILE_B).planes[0]
    assert np.array_equal(east.point, west.point) and np.array_equal(east.normal, west.normal)


def test_voxel_bands_follow_the_distance_from_the_trajectory():
    settings = SurfaceSettings()
    assert settings.band(0.0) == ("near", 0.05) and settings.band(15.0) == ("near", 0.05)
    assert settings.band(15.1) == ("middle", 0.08) and settings.band(40.1) == ("far", 0.16)


# --- tiles meeting at a border


def test_border_vertices_of_two_tiles_match_exactly_in_f64(same_band):
    surface, _ = same_band
    first, second = surface.tiles[TILE_A], surface.tiles[TILE_B]
    assert first.band == second.band == "near"
    east, west = border_points(first, "east"), border_points(second, "west")
    assert len(east) > 100 and np.array_equal(east, west)
    assert np.any(east[:, 2] > 2.0)  # the wall crosses the border
    assert surface.statistics["zip"] == {"inserted": 0, "unmatched": 0}


def test_a_band_seam_has_no_t_junction(band_seam):
    surface, _ = band_seam
    first, second = surface.tiles[TILE_A], surface.tiles[TILE_B]
    assert (first.band, first.voxel, second.band, second.voxel) == ("near", 0.05, "middle", 0.08)
    assert surface.statistics["zip"]["inserted"] > 100
    east, west = border_points(first, "east"), border_points(second, "west")
    assert t_junctions(west, first, "east") == 0 and t_junctions(east, second, "west") == 0
    # Both sides now have the same border vertices, but for a few at the ends of the street
    nearest = np.min(np.linalg.norm(east[:, None, :] - west[None, :, :], axis=2), axis=1)
    assert np.count_nonzero(nearest > 1e-6) <= surface.statistics["zip"]["unmatched"]
    assert np.mean(nearest <= 1e-6) > 0.97


def test_vertices_are_f32_relative_to_the_tile_origin(same_band):
    surface, _ = same_band
    mesh = surface.tiles[TILE_A]
    vertices = mesh.vertices()
    assert vertices.dtype == np.float32 and mesh.origin.dtype == np.float64
    assert np.abs(vertices + mesh.origin - mesh.positions).max() < 1e-5
    assert np.all(mesh.frame.inward(mesh.positions) >= -1e-7)  # cut to the tile


# --- holes, kerbs and walls


def test_a_hole_in_the_road_is_filled_and_flagged(same_band):
    surface, layout = same_band
    mesh = surface.tiles[TILE_A]
    filled = (mesh.flags & FILLED) > 0
    centre = centroids(mesh)
    assert 1.2 < areas(mesh)[filled].sum() < HOLE_SIDE ** 2
    assert np.all(np.abs(centre[filled, 0] - layout["hole"][0]) < HOLE_SIDE / 2)
    assert np.all(np.abs(centre[filled, 2]) < 0.02)
    assert mesh.statistics["road_holes"]["filled"] == 1
    loops = boundary_loops(mesh.triangles, len(mesh.positions))
    assert not [loop for loop in loops if signed_area_xy(mesh.positions[loop]) < 0]  # no hole left
    assert not np.any(surface.tiles[TILE_B].flags & FILLED)


def test_a_hole_in_a_wall_stays_open(same_band):
    surface, layout = same_band
    mesh = surface.tiles[TILE_B]
    centre = centroids(mesh)
    window = ((np.abs(centre[:, 0] - layout["window"][0]) < WINDOW_SIDE / 2 - 0.15)
              & (np.abs(centre[:, 2] - layout["window"][1]) < WINDOW_SIDE / 2 - 0.15))
    assert not window.any() and not np.any(mesh.flags & FILLED)
    loops = boundary_loops(mesh.triangles, len(mesh.positions))
    around = [loop for loop in loops if np.all(np.abs(mesh.positions[loop, 0] - layout["window"][0]) < WINDOW_SIDE)
              and np.all(np.abs(mesh.positions[loop, 2] - layout["window"][1]) < WINDOW_SIDE)]
    assert len(around) == 1  # the window's border is still open


def test_the_kerb_top_stays_ground_and_its_side_is_steep(same_band):
    surface, layout = same_band
    for mesh in surface.tiles.values():
        slope, centre = slopes_deg(mesh.positions, mesh.triangles), centroids(mesh)
        side = (np.abs(centre[:, 1] - layout["kerb_y"]) < 0.04) & (centre[:, 2] > 0.04) & (centre[:, 2] < 0.11)
        top = (centre[:, 1] > layout["kerb_y"] + 0.2) & (centre[:, 1] < layout["kerb_y"] + 2.5)
        road = (centre[:, 1] < layout["kerb_y"] - 0.2) & ~((mesh.flags & FILLED) > 0)
        # the edges round off within the TSDF's lateral reach (3 voxels) and a voxel
        assert side.sum() > 100 and np.all(slope[side] > 30.0)  # an obstacle by the slope rule (18.7)
        assert np.all(slope[top] < 30.0) and np.all(slope[road] < 30.0)
        assert np.abs(np.median(centre[top, 2]) - KERB_HEIGHT) < 0.01 and np.abs(np.median(centre[road, 2])) < 0.01


# --- the sweep count, polygons


def test_faces_seen_in_one_sweep_only_are_dropped():
    frame = tile_frame(TILE_A)
    centre = frame.origin
    x, y = grid(np.arange(centre[0] - 3, centre[0] + 3, SPACING), np.arange(centre[1] - 2, centre[1] + 2, SPACING))
    points = np.column_stack([x, y, np.zeros(len(x))])
    normals, weights = oriented_weights(points, np.tile([0.0, 0.0, 1.0], (len(points), 1)), np.array([centre + [0, 0, 1.8]]))
    west = points[points[:, 0] < centre[0]]
    surface = build_surface(points, normals, weights, [points, west], np.array([centre]), WORKING)
    mesh = surface.tiles[TILE_A]
    xs = centroids(mesh)[:, 0]
    assert mesh.statistics["unseen_dropped"] > 0
    assert np.all(xs < centre[0] + 0.5) and np.any(xs < centre[0] - 2.5)


def test_a_speck_over_the_road_is_dropped():
    """Road-class fused points a few centimetres over the road made specks the car's floor touched (task 21.6)."""
    frame = tile_frame(TILE_A)
    centre = frame.origin
    x, y = grid(np.arange(centre[0] - 3, centre[0] + 3, SPACING), np.arange(centre[1] - 2, centre[1] + 2, SPACING))
    road = np.column_stack([x, y, np.zeros(len(x))])
    x, y = grid(np.arange(centre[0] - 0.04, centre[0] + 0.04, SPACING), np.arange(centre[1] - 0.04, centre[1] + 0.04, SPACING))
    speck = np.column_stack([x, y, np.full(len(x), 0.4)])
    points = np.vstack([road, speck])
    normals, weights = oriented_weights(points, np.tile([0.0, 0.0, 1.0], (len(points), 1)), np.array([centre + [0, 0, 1.8]]))
    surface = build_surface(points, normals, weights, [points, points], np.array([centre]), WORKING)
    mesh = surface.tiles[TILE_A]
    assert mesh.statistics["small_pieces_dropped"] > 0
    assert surface.statistics["small_pieces_dropped"] == mesh.statistics["small_pieces_dropped"]
    assert np.abs(centroids(mesh)[:, 2]).max() < 0.1
    assert areas(mesh).sum() > 20.0


def test_ear_clipping_and_flips_triangulate_a_concave_polygon():
    polygon = np.array([[0, 0], [4, 0], [4, 3], [2, 1], [0, 3]], dtype=float)
    triangles = delaunay_flips(polygon, ear_clip(polygon))
    assert len(triangles) == 3
    area = sum(abs(signed_area_xy(np.column_stack([polygon[list(t)], np.zeros(3)]))) for t in triangles)
    assert area == pytest.approx(abs(signed_area_xy(np.column_stack([polygon, np.zeros(5)]))))
    edges = {frozenset(e) for t in triangles for e in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0]))}
    assert all(frozenset((i, (i + 1) % 5)) in edges for i in range(5))


# --- the stage, on a small pack


def test_the_surface_stage_builds_tiles_from_the_packs_fused_points(tmp_path):
    x, y = grid(np.arange(-5.0, 15.0, 0.05), np.arange(-4.0, 4.0, 0.05))
    ground = np.column_stack([x, y, np.zeros(len(x))])
    scene = Scene(frames=10, positions=[(float(f), 0.0, 0.0) for f in range(10)],
                  sweeps={f: ground[(np.abs(ground[:, 0] - f) < 6.0)][::3] for f in range(10)},
                  fused=(ground, np.full(len(ground), ROAD, dtype=np.uint8)))
    pack = write_scene(tmp_path / "flat", scene)
    configuration = parse_configuration({
        "avis_pipeline": 1, "source": {"pack": str(pack)}, "rig": {"lidars": ["velodyne"]},
        "stages": {"deskew": {"point_time": "instantaneous"}, "dynamic_removal": {"methods": ["free_space"]},
                   "surface": {"voxel": {"near": 0.1, "middle": 0.12, "far": 0.2}}},
    }, base=Path("."), name="test")
    plan = make_plan(configuration)
    assert not plan.errors, plan.errors
    context = BuildContext(recording=plan.recording, plan=plan, output=tmp_path / "world")
    for name in ("time_sync", "calibration", "deskew", "trajectory", "dynamic_removal", "actors", "surface"):
        stage = plan.stage(name)
        if not stage.skipped:
            stage.make().run(context)
    surface = context.results["surface"]
    assert surface.tiles and all(mesh.voxel == 0.1 for mesh in surface.tiles.values())
    total = sum(areas(mesh).sum() for mesh in surface.tiles.values())
    assert total == pytest.approx(20.0 * 8.0, rel=0.05)
    for mesh in surface.tiles.values():
        assert np.all(slopes_deg(mesh.positions, mesh.triangles) < 5.0)
    settings = context.settings["surface"]
    assert settings["voxel_m"] == {"near": 0.1, "middle": 0.12, "far": 0.2} and settings["min_sweeps"] == 2
    assert settings["statistics"]["tiles"] == len(surface.tiles)


def test_a_vertex_marching_cubes_puts_inside_a_cube_is_kept():
    """Lewiner's method adds a vertex inside the cube in some ambiguous cases (found on KITTI-360, task 18.10):
    it's kept at scikit-image's position. That position is float32 in its block, so it moves by nanometres with
    where the cube sits among the blocks; blocks are fixed on the anchor's grid, so a build always gets the same."""
    import itertools

    from avis_world.tsdf import SparseTsdf, extract_mesh, pack

    cells = np.array(list(itertools.product((0, 1), repeat=3)))
    values = np.array([0.047, -0.077, -0.022, 0.003, -0.014, 0.017, 0.048, 0.091])

    def mesh_at(offset):
        keys = pack(cells + offset)
        order = np.argsort(keys)
        return extract_mesh(SparseTsdf(0.1, 0.3, keys[order], values[order], np.ones(8)))

    positions, triangles = mesh_at(np.zeros(3, dtype=np.int64))
    grid = positions / 0.1 - 0.5
    inside = (np.abs(grid - np.round(grid)) > 1e-6).sum(axis=1) > 1
    assert inside.sum() == 1 and np.all((grid[inside] > 0) & (grid[inside] < 1))
    assert inside[triangles].any() and triangles.max() < len(positions)
    for offset in ([31, 0, 0], [31, 31, 31], [-40, 7, 64]):  # the cube across block borders, and elsewhere
        shifted, again = mesh_at(np.array(offset))
        assert np.array_equal(again, triangles)
        assert np.abs(shifted - positions - 0.1 * np.array(offset)).max() < 1e-7
