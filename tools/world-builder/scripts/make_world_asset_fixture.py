"""Writes ``tests/data/world_asset/two_tiles/``: the hand-made world asset pack of the C++ reader tests.

It stands in until task 18.9's synthetic world exists (docs/tasks/16-geo-and-world-assets.md §16.5
to §16.7). It has the manifest, the tile index (04a §6.2, appendices B and C), one glTF tile per
entry content (04a §6.1, with the AVIS_face_attributes of appendix A), the actors (04a §7, appendix
D) and the routes and spawns (appendix E). The textures come with task 22, so their hashes are
placeholders.

The pack, around Karlsruhe:
- anchor P, pinned at version 2: leaf tiles A and B (B east of A), each at versions 1 and 2 (B's two
  versions have the same content, as an unchanged tile of a new cell version does), and A's level-19
  LOD at version 2;
- anchor Q, east of P, pinned at version 1: leaf tile C at version 1, and a newer, unpinned version 2.

Each tile is a 4 × 4 grid of quads over its cell: grid point (i, j) is at the Mercator grid position
(x + i/4, y + j/4) of the tile's level, at 115 m plus a bump that is 0 on every leaf grid line, so
border vertices lie on the border planes and neighbours share them (04a §3.5). Positions are relative
to the tile origin (its centre at 115 m) in the anchor frame, in glTF's y-up axes; normals are the
vertices' area-weighted face normals. The faces are road, with a sidewalk row along the north edge, a
vegetation quad in the south-east corner, one unknown face and one filled face (and one changed face
in A's version 2). Tile C's bump is steep enough that some faces are above the 30° slope limit.

The actors: a person (track 3) walking north in Q and a car (track 7) driving east and turning left in
P, both recorded; a van (track 5) parked in Q, and a car (track 12) parked in P that both drives saw,
so it's listed once per drive. The routes: recorded_drive in P, with speed hints and its timed poses,
and detour in Q; the spawns: start and middle on recorded_drive, and junction at a pose in Q.

Usage (from ``tools/world-builder``)::

    uv run python scripts/make_world_asset_fixture.py            # writes the files
    uv run python scripts/make_world_asset_fixture.py --check    # fails if they're out of date
"""

from __future__ import annotations

from argparse import ArgumentParser
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

import numpy as np
import xxhash

from avis_world import geo
from avis_world.class_table import ClassTable, load_class_table

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_OUTPUT = REPOSITORY_ROOT / "tests" / "data" / "world_asset" / "two_tiles"

INDEX_MAGIC = b"AVWI"
INDEX_VERSION = (1, 0)
HEADER = struct.Struct("<4sHHIIIIQ")  # 32 bytes (04a appendix C)
ENTRY = struct.Struct("<QQdddQQffffffIIIHBBQ")  # 104 bytes
assert HEADER.size == 32 and ENTRY.size == 104

ACTORS_MAGIC = b"AVWA"
ACTORS_VERSION = (1, 0)
ACTORS_HEADER = struct.Struct("<4sHHIIIIIIQQ")  # 48 bytes (04a appendix D)
RECORDED_ACTOR = struct.Struct("<QQffffIIBB6x")  # 48 bytes
STATIONARY_ACTOR = struct.Struct("<QdddddddffffIHBB8x")  # 96 bytes
TRACK_SAMPLE = struct.Struct("<qddddddd")  # 64 bytes
assert ACTORS_HEADER.size == 48 and RECORDED_ACTOR.size == 48
assert STATIONARY_ACTOR.size == 96 and TRACK_SAMPLE.size == 64
HEIGHT_OFFSET_LARGE = 1

GROUND_HEIGHT_M = 115.0  # the tile origins' ellipsoidal height
GRID = 4  # quads along a tile edge

# The bump's amplitude per tile content. A's version 2, its LOD and B share one surface, so their
# borders and the LOD's agree.
AMPLITUDE_M = {"a1": 0.2, "a2": 0.3, "b": 0.3, "a2-lod19": 0.3, "c1": 6.0, "c2": 1.0}

UNKNOWN, ROAD, SIDEWALK, VEGETATION = 0, 1, 3, 30
CAR, VAN, PERSON = 40, 43, 48
FACE_FILLED, FACE_CHANGED = 1, 2


def placeholder_hash(*parts) -> int:
    """A stable 64-bit stand-in for an xxh3 (the textures don't exist yet)."""
    text = "/".join(str(part) for part in parts).encode()
    return int.from_bytes(hashlib.blake2b(text, digest_size=8).digest(), "little")


def tile_origin(tile: geo.CellId, anchor: geo.CellId) -> np.ndarray:
    """The tile origin, its centre at GROUND_HEIGHT_M, in the anchor frame."""
    centre = geo.cell_centre_geodetic(tile)
    return geo.geodetic_to_anchor(geo.Geodetic(centre.latitude_deg, centre.longitude_deg, GROUND_HEIGHT_M), anchor)


def tile_points(tile: geo.CellId, anchor: geo.CellId, amplitude_m: float) -> np.ndarray:
    """The grid's points in the anchor frame (f64), row by row from the north-west corner."""
    leaves = 1 << (geo.LEAF_LEVEL - tile.level)
    points = []
    for j in range(GRID + 1):
        for i in range(GRID + 1):
            x = tile.x + i / GRID
            y = tile.y + j / GRID
            on_grid = geo.grid_corner_geodetic(tile.level, x, y)
            bump = amplitude_m * math.sin(math.pi * x * leaves) * math.sin(math.pi * y * leaves)
            point = geo.Geodetic(on_grid.latitude_deg, on_grid.longitude_deg, GROUND_HEIGHT_M + bump)
            points.append(geo.geodetic_to_anchor(point, anchor))
    return np.array(points)


def tile_faces(content: str) -> tuple[list[tuple[int, int, int]], list[int], list[int]]:
    """The triangles (counter-clockwise seen from above), their classes and flags, quad by quad."""
    triangles, classes, flags = [], [], []
    for j in range(GRID):
        for i in range(GRID):
            nw = j * (GRID + 1) + i
            ne, sw = nw + 1, nw + GRID + 1
            se = sw + 1
            for half, triangle in enumerate(((sw, se, ne), (sw, ne, nw))):
                face_class = SIDEWALK if j == 0 else ROAD
                if i == GRID - 1 and j == GRID - 1:
                    face_class = VEGETATION
                if (i, j, half) == (1, 1, 1):
                    face_class = UNKNOWN
                face_flags = 0
                if (i, j, half) == (2, 2, 0):
                    face_flags |= FACE_FILLED
                if content == "a2" and (i, j, half) == (1, 2, 0):
                    face_flags |= FACE_CHANGED
                triangles.append(triangle)
                classes.append(face_class)
                flags.append(face_flags)
    return triangles, classes, flags


def to_gltf_axes(points: np.ndarray) -> np.ndarray:
    """Avis axes (x east, y north, z up) to glTF's y up, (x, z, -y): the inverse of the importer's RotX(+90°)."""
    return np.stack([points[:, 0], points[:, 2], -points[:, 1]], axis=1)


def write_glb(positions: np.ndarray, normals: np.ndarray, triangles, attributes: dict[str, list[int]]) -> bytes:
    """One mesh with one primitive: POSITION, NORMAL, u16 indices and the four AVIS_face_attributes arrays."""
    binary = bytearray()
    views: list[dict] = []
    accessors: list[dict] = []

    def add(data: bytes, accessor: dict) -> int:
        while len(binary) % 4:
            binary.append(0)
        views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
        binary.extend(data)
        accessors.append({"bufferView": len(views) - 1, **accessor})
        return len(accessors) - 1

    gltf_positions = to_gltf_axes(positions).astype("<f4")
    gltf_normals = to_gltf_axes(normals).astype("<f4")
    position = add(
        gltf_positions.tobytes(),
        {
            "componentType": 5126,
            "count": len(gltf_positions),
            "type": "VEC3",
            "min": [float(v) for v in gltf_positions.min(axis=0)],
            "max": [float(v) for v in gltf_positions.max(axis=0)],
        },
    )
    normal = add(gltf_normals.tobytes(), {"componentType": 5126, "count": len(gltf_normals), "type": "VEC3"})
    indices = add(
        np.array(triangles, dtype="<u2").tobytes(),
        {"componentType": 5123, "count": 3 * len(triangles), "type": "SCALAR"},
    )
    face_accessors = {
        name: add(bytes(values), {"componentType": 5121, "count": len(values), "type": "SCALAR"})
        for name, values in attributes.items()
    }
    while len(binary) % 4:
        binary.append(0)

    document = {
        "asset": {"version": "2.0", "generator": "make_world_asset_fixture.py"},
        "extensionsUsed": ["AVIS_face_attributes"],
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "meshes": [
            {
                "primitives": [
                    {
                        "attributes": {"POSITION": position, "NORMAL": normal},
                        "indices": indices,
                        "mode": 4,
                        "extensions": {"AVIS_face_attributes": face_accessors},
                    }
                ]
            }
        ],
        "buffers": [{"byteLength": len(binary)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    text = json.dumps(document, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    length = 12 + 8 + len(text) + 8 + len(binary)
    return (
        struct.pack("<4sII", b"glTF", 2, length)
        + struct.pack("<I4s", len(text), b"JSON")
        + text
        + struct.pack("<I4s", len(binary), b"BIN\0")
        + bytes(binary)
    )


def build_tile(
    tile: geo.CellId, anchor: geo.CellId, content: str, class_table: ClassTable
) -> tuple[bytes, np.ndarray, np.ndarray]:
    """The tile's .glb, and its bounds relative to the origin (f32)."""
    origin = tile_origin(tile, anchor)
    points = tile_points(tile, anchor, AMPLITUDE_M[content])
    triangles, classes, flags = tile_faces(content)

    normals = np.zeros_like(points)
    for a, b, c in triangles:
        face = np.cross(points[b] - points[a], points[c] - points[a])  # twice the area, along the winding's normal
        for vertex in (a, b, c):
            normals[vertex] += face
    normals /= np.linalg.norm(normals, axis=1, keepdims=True)

    positions = (points - origin).astype(np.float32)
    attributes = {
        "class": classes,
        "material": [0] * len(classes),
        "reflectivity": [round(class_table.get(c).default_reflectivity * 255) for c in classes],
        "flags": flags,
    }
    glb = write_glb(positions.astype(np.float64), normals, triangles, attributes)
    return glb, positions.min(axis=0), positions.max(axis=0)


def file_name(cell: geo.CellId) -> str:
    return f"{cell.level}_{cell.x}_{cell.y}"


def yaw_quaternion(yaw_rad: float) -> tuple[float, float, float, float]:
    """A rotation about z as (w, x, y, z)."""
    return (math.cos(yaw_rad / 2.0), 0.0, 0.0, math.sin(yaw_rad / 2.0))


def flags_of(height_offset_m: float) -> int:
    return HEIGHT_OFFSET_LARGE if abs(height_offset_m) > 0.10 else 0


def build_actors(anchor_p: geo.CellId, anchor_q: geo.CellId) -> bytes:
    """actors.bin (04a appendix D): poses in the anchor frame of the cell where each actor starts."""
    second = 1_000_000_000
    # (track, class, extent, anchor, height offset, samples (time, position, yaw)), sorted by track
    recorded = [
        (3, PERSON, (0.6, 0.6, 1.8), anchor_q, 0.15,
         [(2 * second + i * second // 2, (-190.0, 10.0 + 0.7 * i, 116.05), math.pi / 2) for i in range(3)]),
        (7, CAR, (4.4, 1.8, 1.5), anchor_p, 0.02,
         [(second + i * second // 2, (-20.0 + 5.0 * i, 12.0 + 0.25 * i * i, 115.8), 0.1 * i) for i in range(5)]),
    ]
    # (track, class, extent, anchor, position, yaw, height offset, source drive), sorted by (track, drive)
    stationary = [
        (5, VAN, (5.0, 2.0, 2.2), anchor_q, (-180.0, 20.0, 116.2), math.radians(-30.0), -0.03, 0),
        (12, CAR, (4.5, 1.8, 1.45), anchor_p, (5.0, 8.0, 115.8), math.pi, 0.04, 0),
        (12, CAR, (4.5, 1.8, 1.45), anchor_p, (5.2, 8.1, 115.92), math.radians(179.0), 0.12, 1),
    ]
    actors, samples = [], []
    for track, actor_class, extent, anchor, offset, track_samples in recorded:
        actors.append(RECORDED_ACTOR.pack(
            anchor.value, len(samples), *extent, offset, track, len(track_samples), actor_class, flags_of(offset)))
        samples.extend(TRACK_SAMPLE.pack(t, *position, *yaw_quaternion(yaw)) for t, position, yaw in track_samples)
    parked = [
        STATIONARY_ACTOR.pack(
            anchor.value, *position, *yaw_quaternion(yaw), *extent, offset, track, drive, actor_class,
            flags_of(offset))
        for track, actor_class, extent, anchor, position, yaw, offset, drive in stationary
    ]
    samples_offset = ACTORS_HEADER.size + RECORDED_ACTOR.size * len(actors) + STATIONARY_ACTOR.size * len(parked)
    header = ACTORS_HEADER.pack(
        ACTORS_MAGIC, *ACTORS_VERSION, ACTORS_HEADER.size, RECORDED_ACTOR.size, STATIONARY_ACTOR.size,
        TRACK_SAMPLE.size, len(actors), len(parked), len(samples), samples_offset)
    return header + b"".join(actors) + b"".join(parked) + b"".join(samples)


def build_routes(anchor_p: geo.CellId, anchor_q: geo.CellId) -> bytes:
    """routes.yaml (04a appendix E)."""
    def numbers(values) -> str:
        return "[" + ", ".join(repr(float(v)) for v in values) + "]"

    drive_points = [(-30.0, 12.0, 115.6), (-20.0, 12.0, 115.6), (-10.0, 13.0, 115.6), (0.0, 15.0, 115.7),
                    (10.0, 18.0, 115.7)]
    lines = [
        "# The routes and spawns of the two-tile test pack (task 16.7), written by",
        "# tools/world-builder/scripts/make_world_asset_fixture.py.",
        "format_version: { major: 1, minor: 0 }",
        "routes:",
        "  - name: recorded_drive",
        f"    anchor: \"{anchor_p}\"",
        "    points: [" + ", ".join(numbers(p) for p in drive_points) + "]",
        "    speed_hints_mps: " + numbers([8.0, 9.0, 10.0, 10.0, 8.5]),
        "    timed:",
    ]
    for i, point in enumerate(drive_points):
        following = drive_points[min(i + 1, len(drive_points) - 1)]
        previous = drive_points[min(i, len(drive_points) - 2)]
        yaw = math.atan2(following[1] - previous[1], following[0] - previous[0])
        lines.append(
            f"      - {{ time_ns: {i * 1_000_000_000}, position: {numbers(point)}, "
            f"orientation: {numbers(yaw_quaternion(yaw))} }}")
    lines += [
        "  - name: detour",
        f"    anchor: \"{anchor_q}\"",
        "    points: [[-195.0, 0.0, 116.0], [-185.0, 0.0, 116.0], [-185.0, 10.0, 116.0]]",
        "spawns:",
        "  - { name: start, on_route: recorded_drive, at_m: 0.0 }",
        "  - { name: middle, on_route: recorded_drive, at_m: 25.0, speed_mps: 6.5 }",
        f"  - {{ name: junction, anchor: \"{anchor_q}\", position: [-185.0, 10.0, 116.0], "
        f"orientation: {numbers(yaw_quaternion(math.pi / 2))} }}",
        "",
    ]
    return "\n".join(lines).encode()


def build() -> dict[str, bytes]:
    point = geo.Geodetic(49.0069, 8.4037, GROUND_HEIGHT_M)
    anchor_p = geo.CellId.containing(point, geo.ANCHOR_LEVEL)
    anchor_q = geo.CellId.from_xyz(geo.ANCHOR_LEVEL, anchor_p.x + 1, anchor_p.y)
    leaves_per_anchor = 1 << (geo.LEAF_LEVEL - geo.ANCHOR_LEVEL)
    tile_a = geo.CellId.from_xyz(geo.LEAF_LEVEL, anchor_p.x * leaves_per_anchor + 7, anchor_p.y * leaves_per_anchor + 7)
    tile_b = geo.CellId.from_xyz(geo.LEAF_LEVEL, tile_a.x + 1, tile_a.y)
    tile_c = geo.CellId.from_xyz(geo.LEAF_LEVEL, anchor_q.x * leaves_per_anchor, tile_a.y)
    lod_a = tile_a.ancestor(19)
    for tile, anchor in ((tile_a, anchor_p), (tile_b, anchor_p), (tile_c, anchor_q), (lod_a, anchor_p)):
        assert tile.ancestor(geo.ANCHOR_LEVEL) == anchor

    # (tile, version, content id, textures, source drive)
    entries = [
        (tile_a, 1, "a1", 1, 0),
        (tile_a, 2, "a2", 2, 1),
        (tile_b, 1, "b", 1, 0),
        (tile_b, 2, "b", 1, 0),
        (lod_a, 2, "a2-lod19", 0, 1),
        (tile_c, 1, "c1", 0, 0),
        (tile_c, 2, "c2", 1, 1),
    ]
    entries.sort(key=lambda e: (e[0].value, e[0].level, e[1]))

    class_table = load_class_table()
    files: dict[str, bytes] = {}
    textures: list[int] = []
    packed = []
    for tile, version, content, texture_count, drive in entries:
        anchor = tile.ancestor(geo.ANCHOR_LEVEL)
        origin = tile_origin(tile, anchor)
        glb, low, high = build_tile(tile, anchor, content, class_table)
        gltf_hash = xxhash.xxh3_64_intdigest(glb)
        files[f"tiles/{file_name(anchor)}/{file_name(tile)}.{tile.level}.{gltf_hash:016x}.glb"] = glb
        texture_first = len(textures)
        textures.extend(placeholder_hash("texture", content, i) for i in range(texture_count))
        packed.append(
            ENTRY.pack(
                tile.value,
                anchor.value,
                *origin,
                gltf_hash,
                0,  # appearance asset hash
                *low,
                *high,
                version,
                texture_first,
                texture_count,
                drive,
                tile.level,
                0,  # appearance kind: none
                0,  # reserved
            )
        )
    texture_table_offset = HEADER.size + ENTRY.size * len(packed)
    index = HEADER.pack(
        INDEX_MAGIC, *INDEX_VERSION, HEADER.size, ENTRY.size, len(packed), len(textures), texture_table_offset
    )
    index += b"".join(packed) + b"".join(struct.pack("<Q", t) for t in textures)

    manifest = f"""\
# The hand-made two-tile pack of the C++ reader tests (tasks 16.5 to 16.7), written by
# tools/world-builder/scripts/make_world_asset_fixture.py; the texture hashes are placeholders.
format_version: {{ major: 1, minor: 0 }}
world_id: two_tiles
name: Two-tile test pack
licence: CC0-1.0
datum: {{ realisation: itrf2020, epoch: 2020.0 }}
drives:
  - id: drive_2023
    recording_id: test_2023_06_01_drive_0001
    time_window: {{ start_ns: 1000000000, end_ns: 61000000000 }}
    epoch: 2023.42
    sun: {{ azimuth_deg: 151.5, elevation_deg: 58.25 }}
  - id: drive_2024
    recording_id: test_2024_09_12_drive_0003
    time_window: {{ start_ns: 0, end_ns: 45500000000 }}
    epoch: 2024.70
    sun: {{ azimuth_deg: 201.0, elevation_deg: 37.5 }}
    main: true
cell_versions:
  "{anchor_q}": 1
  "{anchor_p}": 2
capabilities: [semantics, reflectivity, recorded_actors, stationary_actors, some_future_capability]
class_table_version: 1
reconstruction:
  voxel_size_m: 0.05
  tsdf: {{ truncation_voxels: 3, min_sweeps: 2 }}
  carving: {{ min_rays: 3, min_sweeps: 2 }}
  small_hole_area_m2: 1.0
  lods: [20, 19]
tile_quality:
  - {{ tile: "{tile_b}", coverage: 0.81, pose_quality: 0.9, absolute_accuracy_m: 0.08 }}
  - {{ tile: "{tile_a}", coverage: 0.95, pose_quality: 0.97, absolute_accuracy_m: 0.04 }}
tool:
  version: 0.1.0
  configuration_hash: 00112233445566ff
  lock_hash: 8899aabbccddeeff
"""
    return {
        "manifest.yaml": manifest.encode(),
        "index.bin": index,
        "actors.bin": build_actors(anchor_p, anchor_q),
        "routes.yaml": build_routes(anchor_p, anchor_q),
        **files,
    }


def main() -> int:
    parser = ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--check", action="store_true", help="fail if the files are out of date")
    arguments = parser.parse_args()

    files = build()
    tiles = arguments.output / "tiles"
    existing = {path.relative_to(arguments.output).as_posix() for path in tiles.rglob("*.glb")} if tiles.is_dir() else set()
    if arguments.check:
        stale = [
            name
            for name, data in files.items()
            if not (arguments.output / name).is_file() or (arguments.output / name).read_bytes() != data
        ]
        stale += sorted(existing - files.keys())
        if stale:
            print(f"out of date: {', '.join(stale)}", file=sys.stderr)
            return 1
        return 0
    for name in sorted(existing - files.keys()):
        (arguments.output / name).unlink()  # a tile of an earlier content
    for name, data in files.items():
        path = arguments.output / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
