"""Writes ``tests/data/worlds/synthetic/``: the synthetic test world (13 §6, task 18.9).

A small world asset pack from procedural geometry, so the World, the Workbench and the C++ readers are
tested without a dataset. It goes through the same writer as a real build (``avis_world.pack.write_pack``,
task 18.7): the four leaf tiles of one level-19 cell near Karlsruhe, all in one anchor cell, cut and zipped
like reconstructed tiles (18.6), with every LOD (18.7). In the cell's centre, x east and y north
(metres), heights above the ground level ``GROUND_HEIGHT_M``:

- a **road** along x, ``|y| <= 5``, with a dashed centre line (brighter reflectivity, still ``road``);
- **kerbs** 0.15 m high at ``y = ±5`` and **sidewalks** to ``|y| = 9``;
- south of the road, **terrain** at sidewalk height, with a **hole** in it (no faces at 10 ≤ x ≤ 12,
  −14 ≤ y ≤ −12: ``ground`` answers ``no_ground`` there);
- north, a building: a **wall** at ``y = 9`` up to 6 m and its flat **roof** (``building``);
- a **bridge deck** over the road at −16 ≤ x ≤ −10, from the wall to ``y = −9``: its top is ``road``
  (drivable, 5 m up), its sides and underside ``bridge``, on one pier; the ``ground`` rule under it finds
  the road, not the deck;
- a patch of road under the parked car flagged ``filled`` (as a filled hole would be).

Actors: a car driving west under the bridge and a person crossing the road (recorded), and a car parked
on the road (stationary). The ego vehicle drives east along the road: ``recorded_drive`` with timed poses
at 10 Hz and its spawn ``start``, plus a pose spawn ``under_bridge``.

Usage (from ``tools/world-builder``)::

    uv run python scripts/make_synthetic_world.py            # writes the pack
    uv run python scripts/make_synthetic_world.py --check    # fails if the checked-in pack is out of date
"""

from __future__ import annotations

from argparse import ArgumentParser
import datetime
import math
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace

import numpy as np
import xxhash
import yaml

from avis_world.actors import Actors, RecordedActor, StationaryActor, TrackSample
from avis_world.class_table import load_class_table
from avis_world.geo import CellId, Geodetic, RigidTransform
from avis_world.mesh import FILLED, TileMesh, cut_to_tile
from avis_world.pack import write_pack
from avis_world.parallel import SERIAL
from avis_world.reflectivity import class_defaults, to_byte
from avis_world.routes import Spawn, make_recorded_drive
from avis_world.stages.trajectory import Trajectory
from avis_world.surface import SurfaceSettings, zip_tiles
from avis_world.tiling import tile_frame

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_OUTPUT = REPOSITORY_ROOT / "tests" / "data" / "worlds" / "synthetic"

PLACE = Geodetic(49.0094, 8.4044, 0.0)  # Karlsruhe: the level-19 cell containing this point
GROUND_HEIGHT_M = 162.0  # the road's height above the ellipsoid at the cell's centre (about 115 m above the geoid)
SPACING_M = 1.0
EXTENT_M = 27.0  # the geometry reaches this far from the cell's centre (the cell is about 50 m across)
START = datetime.datetime(2024, 6, 21, 10, 0, tzinfo=datetime.UTC)
RATE_HZ = 10.0
EPOCH = 2024.47

# Surface kinds: (name, class name, reflectivity or None for the class default, face flags)
KINDS = (
    ("road", "road", None, 0),
    ("centre_line", "road", 0.65, 0),
    ("road_filled", "road", None, FILLED),
    ("kerb", "kerb", None, 0),
    ("sidewalk", "sidewalk", None, 0),
    ("terrain", "terrain", None, 0),
    ("wall", "wall", None, 0),
    ("roof", "building", None, 0),
    ("deck", "road", None, 0),
    ("bridge", "bridge", None, 0),
)
KIND = {name: index for index, (name, _, _, _) in enumerate(KINDS)}

ROAD_HALF_WIDTH, SIDEWALK_EDGE, KERB_HEIGHT, ROOF_HEIGHT = 5.0, 9.0, 0.15, 6.0
DECK_X, DECK_Z = (-16.0, -10.0), (4.2, 5.0)
PIER_X, PIER_Y = (-13.5, -12.5), (-9.0, -8.0)
HOLE_X, HOLE_Y = (10.0, 12.0), (-14.0, -12.0)
PARKED = (15.0, -4.0)  # the parked car's centre; the road under it is flagged filled
CAR_EXTENT, PERSON_EXTENT = (4.5, 1.9, 1.5), (0.6, 0.6, 1.8)

PARAMETERS = {
    "place": [PLACE.latitude_deg, PLACE.longitude_deg], "level": 19, "ground_height_m": GROUND_HEIGHT_M,
    "spacing_m": SPACING_M, "extent_m": EXTENT_M, "road_half_width_m": ROAD_HALF_WIDTH,
    "sidewalk_edge_m": SIDEWALK_EDGE, "kerb_height_m": KERB_HEIGHT, "roof_height_m": ROOF_HEIGHT,
    "deck_x_m": list(DECK_X), "deck_z_m": list(DECK_Z), "pier_x_m": list(PIER_X), "pier_y_m": list(PIER_Y),
    "hole_x_m": list(HOLE_X), "hole_y_m": list(HOLE_Y), "parked_m": list(PARKED), "start": START.isoformat(),
    "rate_hz": RATE_HZ, "kinds": [list(kind[:3]) for kind in KINDS],
}


# =====================================================================================================
# Geometry
# =====================================================================================================


class MeshBuilder:
    """Grids of quads in the cell's local coordinates (x, y, height), each face with a surface kind."""

    def __init__(self, centre: np.ndarray):
        self.centre = centre  # the local origin in the anchor frame, at ground level
        self.points: list[np.ndarray] = []
        self.triangles: list[np.ndarray] = []
        self.kinds: list[np.ndarray] = []
        self.count = 0

    def grid(self, a: np.ndarray, b: np.ndarray, point, normal, kind, skip=None) -> None:
        """Quads over ``a × b``; ``point(A, B)`` gives local (x, y, h); faces wound to face ``normal``.
        ``kind`` is a kind name or ``kind(x, y) -> name`` at a quad's centre; ``skip(x, y)`` leaves it out."""
        A, B = np.meshgrid(np.asarray(a, dtype=np.float64), np.asarray(b, dtype=np.float64), indexing="ij")
        local = np.stack(point(A, B), axis=-1)  # na × nb × 3
        na, nb = A.shape
        index = np.arange(na * nb).reshape(na, nb) + self.count
        p00, p10 = index[:-1, :-1].ravel(), index[1:, :-1].ravel()
        p11, p01 = index[1:, 1:].ravel(), index[:-1, 1:].ravel()
        flat = local.reshape(-1, 3)
        first = flat[p10[0] - self.count] - flat[p00[0] - self.count]
        second = flat[p01[0] - self.count] - flat[p00[0] - self.count]
        if np.dot(np.cross(first, second), normal) > 0:
            triangles = np.concatenate([np.column_stack([p00, p10, p11]), np.column_stack([p00, p11, p01])])
        else:
            triangles = np.concatenate([np.column_stack([p00, p11, p10]), np.column_stack([p00, p01, p11])])
        middle = 0.25 * (flat[p00 - self.count] + flat[p10 - self.count] + flat[p11 - self.count] + flat[p01 - self.count])
        middle = np.concatenate([middle, middle])
        if callable(kind):
            kinds = np.array([KIND[kind(x, y)] for x, y in middle[:, :2]], dtype=np.uint8)
        else:
            kinds = np.full(len(triangles), KIND[kind], dtype=np.uint8)
        keep = np.ones(len(triangles), dtype=bool) if skip is None else ~np.array([skip(x, y) for x, y in middle[:, :2]])
        self.points.append(self.centre + flat)
        self.triangles.append(triangles[keep])
        self.kinds.append(kinds[keep])
        self.count += len(flat)

    def box_sides(self, x, y, z, kind, faces=("west", "east", "south", "north", "top", "bottom")) -> None:
        """Faces of an axis-aligned box, facing out; the ones not named are left open."""
        (x0, x1), (y0, y1), (z0, z1) = x, y, z

        def steps(low, high):
            return np.linspace(low, high, max(2, int(round((high - low) / SPACING_M)) + 1))

        xs, ys, zs = steps(x0, x1), steps(y0, y1), steps(z0, z1)
        sides = {
            "west": (ys, zs, lambda B, C: (np.full_like(B, x0), B, C), (-1, 0, 0)),
            "east": (ys, zs, lambda B, C: (np.full_like(B, x1), B, C), (1, 0, 0)),
            "south": (xs, zs, lambda A, C: (A, np.full_like(A, y0), C), (0, -1, 0)),
            "north": (xs, zs, lambda A, C: (A, np.full_like(A, y1), C), (0, 1, 0)),
            "top": (xs, ys, lambda A, B: (A, B, np.full_like(A, z1)), (0, 0, 1)),
            "bottom": (xs, ys, lambda A, B: (A, B, np.full_like(A, z0)), (0, 0, -1)),
        }
        for name in faces:
            a, b, point, normal = sides[name]
            self.grid(a, b, point, np.array(normal, dtype=np.float64), kind(name) if callable(kind) else kind)

    def mesh(self) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """Welded positions (within 1 µm), triangles and kinds."""
        points = np.vstack(self.points)
        keys = np.round((points - self.centre) * 1e6).astype(np.int64)
        _, first, inverse = np.unique(keys, axis=0, return_index=True, return_inverse=True)
        return points[first], inverse.ravel()[np.vstack(self.triangles)], np.concatenate(self.kinds)


def _inside(value: float, interval: tuple[float, float]) -> bool:
    return interval[0] < value < interval[1]


def street(centre: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    builder = MeshBuilder(centre)
    xs = np.arange(-EXTENT_M, EXTENT_M + 0.5 * SPACING_M, SPACING_M)

    def level(height):
        return lambda A, B: (A, B, np.full_like(A, height))

    def road_kind(x, y):
        if abs(y) < 0.15 and math.floor((x + EXTENT_M) / 3.0) % 2 == 0:
            return "centre_line"
        if abs(x - PARKED[0]) < 2.0 and abs(y - PARKED[1]) < 1.0:
            return "road_filled"
        return "road"

    up = np.array([0.0, 0.0, 1.0])
    road_ys = np.union1d(np.arange(-ROAD_HALF_WIDTH, ROAD_HALF_WIDTH + 0.5, SPACING_M), [-0.15, 0.15])
    builder.grid(xs, road_ys, level(0.0), up, road_kind)
    for side in (-1.0, 1.0):
        edge = side * ROAD_HALF_WIDTH
        builder.grid(xs, [0.0, KERB_HEIGHT], lambda A, C, edge=edge: (A, np.full_like(A, edge), C),
                     np.array([0.0, -side, 0.0]), "kerb")
        walk = np.sort([edge, side * SIDEWALK_EDGE])
        builder.grid(xs, np.arange(walk[0], walk[1] + 0.5, SPACING_M), level(KERB_HEIGHT), up, "sidewalk")
    builder.grid(xs, np.arange(-EXTENT_M, -SIDEWALK_EDGE + 0.5, SPACING_M), level(KERB_HEIGHT), up, "terrain",
                 skip=lambda x, y: _inside(x, HOLE_X) and _inside(y, HOLE_Y))
    wall_zs = np.union1d([KERB_HEIGHT], np.arange(1.0, ROOF_HEIGHT + 0.5, SPACING_M))
    builder.grid(xs, wall_zs, lambda A, C: (A, np.full_like(A, SIDEWALK_EDGE), C), np.array([0.0, -1.0, 0.0]), "wall")
    builder.grid(xs, np.arange(SIDEWALK_EDGE, EXTENT_M + 0.5, SPACING_M), level(ROOF_HEIGHT), up, "roof")
    builder.box_sides(DECK_X, (-SIDEWALK_EDGE, SIDEWALK_EDGE), DECK_Z, lambda face: "deck" if face == "top" else "bridge",
                      faces=("west", "east", "south", "top", "bottom"))  # its north end meets the wall
    builder.box_sides(PIER_X, PIER_Y, (KERB_HEIGHT, DECK_Z[0]), "bridge", faces=("west", "east", "south", "north"))
    return builder.mesh()


def ground_height(x: float, y: float) -> float:
    """The ground's height (local) at x, y off the bridge: road, or sidewalk and terrain."""
    return 0.0 if abs(y) <= ROAD_HALF_WIDTH else KERB_HEIGHT


# =====================================================================================================
# Actors, routes and the drive
# =====================================================================================================


def yaw_quaternion(yaw: float) -> np.ndarray:
    return np.array([math.cos(0.5 * yaw), 0.0, 0.0, math.sin(0.5 * yaw)])


def start_ns() -> int:
    return int(START.timestamp()) * 1_000_000_000


def straight(begin, end, speed: float, offset_s: float) -> tuple[np.ndarray, np.ndarray]:
    """Times and local (x, y) along a straight line at ``speed``, sampled at ``RATE_HZ``."""
    begin, end = np.asarray(begin, dtype=np.float64), np.asarray(end, dtype=np.float64)
    count = int(round(np.linalg.norm(end - begin) / speed * RATE_HZ)) + 1
    s = np.linspace(0.0, 1.0, count)
    step_ns = int(round(1e9 / RATE_HZ))
    times = start_ns() + int(round(offset_s * 1e9)) + step_ns * np.arange(count, dtype=np.int64)
    return times, begin + s[:, None] * (end - begin)


def recorded(track_id: int, class_id: int, extent, anchor: CellId, centre: np.ndarray, times, xy, yaw: float) -> RecordedActor:
    samples = []
    for time, (x, y) in zip(times, xy):
        z = ground_height(x, y) + 0.5 * extent[2]
        samples.append(TrackSample(int(time), centre + np.array([x, y, z]), yaw_quaternion(yaw)))
    travel = float(np.linalg.norm(xy - xy[0], axis=1).max())
    return RecordedActor(track_id, class_id, tuple(extent), anchor, samples, travel)


def drive(anchor: CellId, centre: np.ndarray) -> Trajectory:
    """The ego vehicle east along the road's south lane, its origin on the road."""
    times, xy = straight((-24.0, -1.5), (24.0, -1.5), 8.0, 0.0)
    positions = centre + np.column_stack([xy, np.zeros(len(xy))])
    sigma = np.tile(np.array([0.02, 0.02, 0.03, 0.001, 0.001, 0.002], dtype=np.float32), (len(times), 1))
    return Trajectory(anchor=anchor, geo_to_working=RigidTransform(), times_ns=times,
                      rotations=np.tile(np.eye(3), (len(times), 1, 1)), positions=positions,
                      quality=np.ones(len(times), dtype=np.uint8), sigma=sigma, gaps=[])


# =====================================================================================================
# The pack
# =====================================================================================================


def build(output: Path) -> dict:
    table = load_class_table()
    cell = CellId.containing(PLACE, 19)
    frame = tile_frame(cell)
    anchor = frame.anchor
    centre = frame.origin + np.array([0.0, 0.0, GROUND_HEIGHT_M])
    positions, triangles, kinds = street(centre)

    tiles = {}
    for tile in sorted(cell.children()):
        leaf = tile_frame(tile)
        p, t, k = cut_to_tile(positions, triangles, kinds, leaf)
        tiles[tile] = TileMesh(leaf, SPACING_M, "near", p, t, k, {"source": "procedural"})
    zipped = zip_tiles(tiles, SurfaceSettings(zip_tolerance_voxels=0.01))
    class_of = np.array([table.id_of(kind[1]) for kind in KINDS], dtype=np.uint8)
    flags_of = np.array([kind[3] for kind in KINDS], dtype=np.uint8)
    for mesh in tiles.values():
        kind = mesh.flags.astype(np.int64)
        mesh.classes = class_of[kind]
        rho = class_defaults(mesh.classes, table)
        for index, (_, _, value, _) in enumerate(KINDS):
            if value is not None:
                rho[kind == index] = value
        mesh.reflectivity = to_byte(rho)
        mesh.flags = flags_of[kind]

    car, person = table.id_of("car"), table.id_of("person")
    times, xy = straight((24.0, 1.5), (-24.0, 1.5), 10.0, 0.5)
    westbound = recorded(1, car, CAR_EXTENT, anchor, centre, times, xy, math.pi)
    times, xy = straight((5.0, 7.0), (5.0, -7.0), 1.4, 1.0)
    crossing = recorded(2, person, PERSON_EXTENT, anchor, centre, times, xy, -0.5 * math.pi)
    parked = StationaryActor(3, car, CAR_EXTENT, anchor, centre + np.array([PARKED[0], PARKED[1], 0.5 * CAR_EXTENT[2]]),
                             yaw_quaternion(0.0))

    trajectory = drive(anchor, centre)
    route, spawns = make_recorded_drive(trajectory)
    under = centre + np.array([0.5 * (DECK_X[0] + DECK_X[1]), -1.5, 0.0])
    spawns.append(Spawn(name="under_bridge", anchor=anchor, position=tuple(float(v) for v in under),
                        orientation=tuple(float(v) for v in yaw_quaternion(0.0))))

    digest = xxhash.xxh3_64_hexdigest(yaml.safe_dump(PARAMETERS, sort_keys=True).encode())
    configuration = SimpleNamespace(name="synthetic", digest=digest,
                                    world={"name": "Synthetic test world", "licence": "CC0-1.0"})
    recording = SimpleNamespace(directory=Path("synthetic_drive"), dataset="synthetic", epoch=EPOCH)
    context = SimpleNamespace(
        recording=recording, plan=SimpleNamespace(configuration=configuration), pool=SERIAL, warnings=[],
        results={"surface": SimpleNamespace(tiles=tiles), "trajectory": trajectory, "routes": [route], "spawns": spawns,
                 "actors": Actors(recorded=[westbound, crossing], stationary=[parked]),
                 "capabilities": {"semantics", "reflectivity"}},
        settings={"synthetic": {"method": "procedural geometry (scripts/make_synthetic_world.py)", **PARAMETERS,
                                "statistics": {"triangles": int(sum(len(m.triangles) for m in tiles.values())),
                                               "zip": zipped}}})
    context.warn = lambda stage, message: context.warnings.append(f"{stage}: {message}")
    summary = write_pack(context, output)
    if context.warnings:
        raise RuntimeError("; ".join(context.warnings))
    return summary


def files_of(directory: Path) -> dict[str, bytes]:
    return {path.relative_to(directory).as_posix(): path.read_bytes()
            for path in sorted(directory.rglob("*")) if path.is_file()}


def main(argv: list[str] | None = None) -> int:
    parser = ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="the pack's directory (its name is the world id)")
    parser.add_argument("--check", action="store_true", help="compare with the pack instead of writing it")
    arguments = parser.parse_args(argv)
    if not arguments.check:
        summary = build(arguments.output)
        print(f"Wrote {arguments.output}: {summary['tiles']} tiles, {summary['lods']} LOD cells, "
              f"manifest hash {summary['manifest_hash']}")
        return 0
    with tempfile.TemporaryDirectory() as temporary:
        fresh = Path(temporary) / arguments.output.name
        build(fresh)
        expected, actual = files_of(fresh), files_of(arguments.output) if arguments.output.is_dir() else {}
    differing = sorted(name for name in expected.keys() | actual.keys() if expected.get(name) != actual.get(name))
    for name in differing:
        print(f"out of date: {name}", file=sys.stderr)
    if differing:
        print("regenerate with: uv run python scripts/make_synthetic_world.py", file=sys.stderr)
    return 1 if differing else 0


if __name__ == "__main__":
    sys.exit(main())
