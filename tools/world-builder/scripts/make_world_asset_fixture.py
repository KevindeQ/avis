"""Writes ``tests/data/world_asset/two_tiles/``: the hand-made world asset pack of the C++ reader tests.

It stands in until task 18.9's synthetic world exists (docs/tasks/16-geo-and-world-assets.md §16.5).
It has the manifest and the tile index (04a §6.2, appendices B and C); the tiles come with task 16.6,
so the glTF and texture hashes are placeholders until then.

The pack, around Karlsruhe:
- anchor P, pinned at version 2: leaf tiles A and B (B east of A), each at versions 1 and 2 (B's two
  versions have the same content, as an unchanged tile of a new cell version does), and A's level-19
  LOD at version 2;
- anchor Q, east of P, pinned at version 1: leaf tile C at version 1, and a newer, unpinned version 2.

Usage (from ``tools/world-builder``)::

    uv run python scripts/make_world_asset_fixture.py            # writes the files
    uv run python scripts/make_world_asset_fixture.py --check    # fails if they're out of date
"""

from __future__ import annotations

from argparse import ArgumentParser
import hashlib
from pathlib import Path
import struct
import sys

import numpy as np

from avis_world import geo

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_OUTPUT = REPOSITORY_ROOT / "tests" / "data" / "world_asset" / "two_tiles"

INDEX_MAGIC = b"AVWI"
INDEX_VERSION = (1, 0)
HEADER = struct.Struct("<4sHHIIIIQ")  # 32 bytes (04a appendix C)
ENTRY = struct.Struct("<QQdddQQffffffIIIHBBQ")  # 104 bytes
assert HEADER.size == 32 and ENTRY.size == 104

GROUND_HEIGHT_M = 115.0  # the tile origins' ellipsoidal height
TILE_Z_RANGE_M = (-2.0, 8.0)  # the tiles' bounds below and above their origin


def placeholder_hash(*parts) -> int:
    """A stable 64-bit stand-in for an xxh3 (the tiles and textures don't exist yet)."""
    text = "/".join(str(part) for part in parts).encode()
    return int.from_bytes(hashlib.blake2b(text, digest_size=8).digest(), "little")


def tile_geometry(tile: geo.CellId, anchor: geo.CellId) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """The tile origin (its centre at GROUND_HEIGHT_M) and its bounds, in the anchor frame."""
    centre = geo.cell_centre_geodetic(tile)
    origin = geo.geodetic_to_anchor(
        geo.Geodetic(centre.latitude_deg, centre.longitude_deg, GROUND_HEIGHT_M), anchor
    )
    to_anchor = geo.anchor_frame(anchor).inverse()
    corners = to_anchor.apply(geo.tile_corners_ecef(tile)) - origin
    low = corners.min(axis=0)
    high = corners.max(axis=0)
    low[2], high[2] = TILE_Z_RANGE_M
    return origin, low.astype(np.float32), high.astype(np.float32)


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

    textures: list[int] = []
    packed = []
    for tile, version, content, texture_count, drive in entries:
        anchor = tile.ancestor(geo.ANCHOR_LEVEL)
        origin, low, high = tile_geometry(tile, anchor)
        texture_first = len(textures)
        textures.extend(placeholder_hash("texture", content, i) for i in range(texture_count))
        packed.append(
            ENTRY.pack(
                tile.value,
                anchor.value,
                *origin,
                placeholder_hash("gltf", content),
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
# The hand-made two-tile pack of the C++ reader tests (task 16.5), written by
# tools/world-builder/scripts/make_world_asset_fixture.py; the tile and texture hashes are placeholders.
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
capabilities: [semantics, reflectivity, recorded_actors, some_future_capability]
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
    return {"manifest.yaml": manifest.encode(), "index.bin": index}


def main() -> int:
    parser = ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--check", action="store_true", help="fail if the files are out of date")
    arguments = parser.parse_args()

    files = build()
    if arguments.check:
        stale = [name for name, data in files.items() if (arguments.output / name).read_bytes() != data]
        if stale:
            print(f"out of date: {', '.join(stale)}", file=sys.stderr)
            return 1
        return 0
    arguments.output.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (arguments.output / name).write_bytes(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
