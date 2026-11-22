"""
Point cloud tiles (docs/design/04-scenario-and-dataset.md §4.6; keep the two in step): provided fused points split into
25.6 m × 25.6 m XY tiles of the pack's geo frame, 12 bytes per point, in progressive order. Little-endian, not aligned.

Tile index (tiles.avt), header (24 bytes):
    4 bytes   Signature "AVTI"
    u32       Format version (1)
    u32       Payload kind (1 points; 2 is reserved for ground tiles, 04 §4.6a)
    u32       Number of tiles
    f64       Tile size in metres (25.6)
  then per tile, in (tile_y, tile_x) order (100 bytes):
    i32 x2    tile_x, tile_y: the tile covers [tile_x · size, (tile_x + 1) · size) in x, likewise in y
    f64x3 x2  AABB of its points: minimum, maximum
    u32       Number of points
    32 bytes  File name relative to the index, ASCII, zero-padded
    u64       xxh3 of the tile file

Tile (.avp), header (60 bytes):
    4 bytes   Signature "AVPP"
    u32       Format version (1)
    u32       Number of points
    f64x3 x2  AABB: minimum, maximum (the quantisation box)
  then per point (12 bytes):
    u16x3     Position, quantised in the AABB: q = round((p − min) / (max − min) · 65535), 0 on a flat axis
    u8x3      RGB
    u8        Label: the Avis class id (data/world/class_table.yaml)
    u8x2      Normal, octahedral: u = round((o + 1) / 2 · 255) per coordinate of the octahedral map o ∈ [−1, 1]²

Progressive order: any prefix of a tile's points covers the tile roughly uniformly. A point's level is the coarsest
level ℓ (cells of size · 2^−ℓ, ℓ = 1, 2, …) at which it is the first point, in the order of its 2 cm voxel (x, then y,
then z), of a cell that no coarser point already covers; points are stored by level, then in that voxel order.
"""

from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
import struct

import numpy as np
import xxhash

from data_trace.exceptions import ConfigurationError, PackFormatError

TILE_SIZE_M = 25.6
VOXEL_SIZE_M = 0.02
POINT_TILE_INDEX_NAME = "tiles.avt"
INDEX_SIGNATURE = b"AVTI"
TILE_SIGNATURE = b"AVPP"
FORMAT_VERSION = 1
PAYLOAD_POINTS = 1
INDEX_HEADER = struct.Struct("<4sIIId")
INDEX_ENTRY = struct.Struct("<ii3d3dI32sQ")
TILE_HEADER = struct.Struct("<4sII3d3d")
POINT_DTYPE = np.dtype([("position", "<u2", 3), ("colour", "u1", 3), ("label", "u1"), ("normal", "u1", 2)])
QUANTISATION_STEPS = 65535


@dataclass
class PointTile:
    tile_x: int
    tile_y: int
    positions: np.ndarray  # n × 3 f64, pack geo frame
    colours: np.ndarray    # n × 3 u8
    labels: np.ndarray     # n u8
    normals: np.ndarray    # n × 3 unit vectors

    @property
    def file_name(self) -> str:
        return f"tile_{self.tile_x:+05d}_{self.tile_y:+05d}.avp"

    @property
    def point_count(self) -> int:
        return len(self.positions)


@dataclass(frozen=True)
class PointTileEntry:
    tile_x: int
    tile_y: int
    minimum: tuple[float, float, float]
    maximum: tuple[float, float, float]
    point_count: int
    file_name: str
    file_hash: str

    @staticmethod
    def of(tile: PointTile, file_hash: str) -> "PointTileEntry":
        minimum, maximum = _aabb(tile.positions)
        return PointTileEntry(tile_x=tile.tile_x, tile_y=tile.tile_y, minimum=minimum, maximum=maximum,
                              point_count=tile.point_count, file_name=tile.file_name, file_hash=file_hash)


def _aabb(positions: np.ndarray) -> tuple[tuple[float, ...], tuple[float, ...]]:
    if len(positions) == 0:
        return (0.0, 0.0, 0.0), (0.0, 0.0, 0.0)
    return tuple(float(v) for v in positions.min(axis=0)), tuple(float(v) for v in positions.max(axis=0))


def encode_octahedral(normals: np.ndarray) -> np.ndarray:
    normals = np.asarray(normals, dtype=np.float64)
    octahedral = normals[:, :2] / np.maximum(np.abs(normals).sum(axis=1, keepdims=True), 1e-30)
    below = normals[:, 2] < 0
    folded = (1.0 - np.abs(octahedral[:, ::-1])) * np.where(octahedral >= 0, 1.0, -1.0)
    octahedral[below] = folded[below]
    return np.round((np.clip(octahedral, -1.0, 1.0) + 1.0) * 0.5 * 255).astype(np.uint8)


def decode_octahedral(encoded: np.ndarray) -> np.ndarray:
    octahedral = np.asarray(encoded, dtype=np.float64) / 255 * 2.0 - 1.0
    z = 1.0 - np.abs(octahedral).sum(axis=1)
    xy = octahedral.copy()
    below = z < 0
    xy[below] = (1.0 - np.abs(octahedral[below, ::-1])) * np.where(octahedral[below] >= 0, 1.0, -1.0)
    normals = np.column_stack([xy, z])
    return normals / np.linalg.norm(normals, axis=1, keepdims=True)


def progressive_order(positions: np.ndarray, tile_size: float = TILE_SIZE_M, voxel_size: float = VOXEL_SIZE_M) -> np.ndarray:
    """
    The permutation that puts the points in progressive order (see the module documentation)
    """
    count = len(positions)
    if count == 0:
        return np.zeros(0, dtype=np.int64)
    voxels = np.floor((positions - positions.min(axis=0)) / voxel_size).astype(np.int64)
    base = np.lexsort((voxels[:, 2], voxels[:, 1], voxels[:, 0]))
    voxels = voxels[base]

    finest = 0
    while tile_size / 2 ** (finest + 1) > voxel_size:
        finest += 1
    unassigned = finest + 1
    levels = np.full(count, unassigned, dtype=np.int64)
    for level in range(1, finest + 1):
        cell_voxels = max(1, int(round(tile_size / 2 ** level / voxel_size)))
        cells = voxels // cell_voxels
        _, cell_ids = np.unique(cells, axis=0, return_inverse=True)
        cell_ids = cell_ids.reshape(-1)
        covered = np.zeros(cell_ids.max() + 1, dtype=bool)
        covered[cell_ids[levels != unassigned]] = True
        candidates = np.flatnonzero((levels == unassigned) & ~covered[cell_ids])
        _, first = np.unique(cell_ids[candidates], return_index=True)
        levels[candidates[first]] = level
    return base[np.argsort(levels, kind="stable")]


def write_point_tile(path: Path, tile: PointTile):
    count = tile.point_count
    for name, values, shape in (("colours", tile.colours, (count, 3)), ("labels", tile.labels, (count,)), ("normals", tile.normals, (count, 3))):
        if np.shape(values) != shape:
            raise ConfigurationError(f"Tile {tile.file_name}: {name} has shape {np.shape(values)}, not {shape}")
    minimum, maximum = _aabb(tile.positions)
    extent = np.asarray(maximum) - np.asarray(minimum)
    scale = np.divide(QUANTISATION_STEPS, extent, out=np.zeros(3), where=extent > 0)

    points = np.zeros(count, dtype=POINT_DTYPE)
    points["position"] = np.clip(np.round((tile.positions - np.asarray(minimum)) * scale), 0, QUANTISATION_STEPS)
    points["colour"] = tile.colours
    points["label"] = tile.labels
    points["normal"] = encode_octahedral(tile.normals)

    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as file:
        file.write(TILE_HEADER.pack(TILE_SIGNATURE, FORMAT_VERSION, count, *minimum, *maximum))
        file.write(points.tobytes())


def read_point_tile(path: Path) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """
    (positions, colours, labels, normals), dequantised
    """
    data = path.read_bytes()
    if len(data) < TILE_HEADER.size:
        raise PackFormatError(f"\"{path.name}\" is too short for a point tile")
    signature, version, count, *bounds = TILE_HEADER.unpack_from(data, 0)
    if signature != TILE_SIGNATURE or version != FORMAT_VERSION:
        raise PackFormatError(f"\"{path.name}\" isn't a point tile of version {FORMAT_VERSION}")
    if len(data) != TILE_HEADER.size + count * POINT_DTYPE.itemsize:
        raise PackFormatError(f"\"{path.name}\" has the wrong size for {count} points")
    minimum, maximum = np.asarray(bounds[:3]), np.asarray(bounds[3:])
    points = np.frombuffer(data, dtype=POINT_DTYPE, offset=TILE_HEADER.size)
    positions = minimum + points["position"].astype(np.float64) / QUANTISATION_STEPS * (maximum - minimum)
    return positions, points["colour"].copy(), points["label"].copy(), decode_octahedral(points["normal"])


def write_point_tile_index(path: Path, entries: Sequence[PointTileEntry], tile_size: float = TILE_SIZE_M):
    entries = sorted(entries, key=lambda entry: (entry.tile_y, entry.tile_x))
    with open(path, "wb") as file:
        file.write(INDEX_HEADER.pack(INDEX_SIGNATURE, FORMAT_VERSION, PAYLOAD_POINTS, len(entries), tile_size))
        for entry in entries:
            name = entry.file_name.encode("ascii")
            if len(name) > 32:
                raise ConfigurationError(f"Tile file name \"{entry.file_name}\" is longer than 32 bytes")
            file.write(INDEX_ENTRY.pack(entry.tile_x, entry.tile_y, *entry.minimum, *entry.maximum, entry.point_count,
                                        name, int(entry.file_hash, 16)))


def read_point_tile_index(path: Path) -> tuple[float, list[PointTileEntry]]:
    data = path.read_bytes()
    signature, version, kind, count, tile_size = INDEX_HEADER.unpack_from(data, 0)
    if signature != INDEX_SIGNATURE or version != FORMAT_VERSION or kind != PAYLOAD_POINTS:
        raise PackFormatError(f"\"{path.name}\" isn't a point tile index of version {FORMAT_VERSION}")
    if len(data) != INDEX_HEADER.size + count * INDEX_ENTRY.size:
        raise PackFormatError(f"\"{path.name}\" has the wrong size for {count} tiles")
    entries = []
    for index in range(count):
        values = INDEX_ENTRY.unpack_from(data, INDEX_HEADER.size + index * INDEX_ENTRY.size)
        entries.append(PointTileEntry(
            tile_x=values[0], tile_y=values[1], minimum=values[2:5], maximum=values[5:8], point_count=values[8],
            file_name=values[9].rstrip(b"\0").decode("ascii"), file_hash=f"{values[10]:016x}"))
    return tile_size, entries


def verify_point_tiles(index_path: Path) -> list[str]:
    _, entries = read_point_tile_index(index_path)
    problems = []
    for entry in entries:
        path = index_path.parent / entry.file_name
        if not path.is_file():
            problems.append(f"{entry.file_name}: missing")
        elif (actual := xxhash.xxh3_64_hexdigest(path.read_bytes())) != entry.file_hash:
            problems.append(f"{entry.file_name}: xxh3 {actual}, the index says {entry.file_hash}")
    return problems
