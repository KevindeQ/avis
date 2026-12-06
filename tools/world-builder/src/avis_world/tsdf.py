"""A sparse TSDF from oriented points, and marching cubes over it (04b §6.1, D-252).

The voxel grid is the anchor frame's: voxel ``k`` spans ``[k·v, (k+1)·v)`` and its value sits at its
centre ``(k + ½)·v``. Two tiles of one anchor and one voxel size therefore share a grid, and since every
sum runs in a fixed order (points in input order, samples and voxels by key), a voxel seen by the same
points has the same value in both, bit for bit; so do the vertices marching cubes puts on its edges.

- **Integration.** Points are first merged per voxel (weighted mean position and normal, summed weight).
  Each merged sample writes the signed distance ``n · (c − p)`` to the voxels whose centre ``c`` lies
  within the truncation distance along its normal and within ``lateral_voxels`` beside it, clipped to the
  truncation and weighted by the sample's weight times a lateral fall-off. Positive is the side the
  normals face (towards the sensor).
- **Extraction.** Marching cubes (scikit-image, Lewiner) runs per block of voxels; a cube counts only
  when all eight of its corners were seen. Vertices are keyed by the grid edge they lie on and placed
  from the voxel values with ``f64`` arithmetic of our own, so they don't depend on the blocks.
"""

from __future__ import annotations

import warnings
from dataclasses import dataclass

import numpy as np

FIELD_BITS = 21
HALF_RANGE = 1 << (FIELD_BITS - 1)
FIELD_MASK = (1 << FIELD_BITS) - 1


def pack(keys: np.ndarray) -> np.ndarray:
    """Integer voxel keys (n × 3, within ±2²⁰) as one ``i64`` each, ordered like the keys lexicographically."""
    keys = np.asarray(keys, dtype=np.int64).reshape(-1, 3)
    if keys.size and (keys.min() < -HALF_RANGE or keys.max() >= HALF_RANGE):
        raise ValueError("voxel keys out of range: is the grid in an anchor frame?")
    shifted = keys + HALF_RANGE
    return (shifted[:, 0] << (2 * FIELD_BITS)) | (shifted[:, 1] << FIELD_BITS) | shifted[:, 2]


def unpack(packed: np.ndarray) -> np.ndarray:
    packed = np.asarray(packed, dtype=np.int64)
    return np.column_stack([(packed >> (2 * FIELD_BITS)) & FIELD_MASK, (packed >> FIELD_BITS) & FIELD_MASK,
                            packed & FIELD_MASK]) - HALF_RANGE


def packed_offset(offsets: np.ndarray) -> np.ndarray:
    offsets = np.asarray(offsets, dtype=np.int64).reshape(-1, 3)
    return (offsets[:, 0] << (2 * FIELD_BITS)) + (offsets[:, 1] << FIELD_BITS) + offsets[:, 2]


@dataclass(frozen=True)
class TsdfSettings:
    truncation_voxels: float = 3.0  # 04b §6.2
    lateral_voxels: float = 3.0  # how far beside its normal line a sample writes (1.5 left the near road rough, task 21.6)
    block_voxels: int = 32  # marching cubes runs per block of this many voxels a side
    chunk: int = 8192  # samples integrated at once (memory only; the result doesn't depend on it)

    def as_dict(self) -> dict:
        return {"truncation_voxels": self.truncation_voxels, "lateral_voxels": self.lateral_voxels}


@dataclass
class SparseTsdf:
    voxel: float
    truncation: float
    keys: np.ndarray  # n i64, packed, sorted
    sdf: np.ndarray  # n f64, metres, within ±truncation
    weight: np.ndarray  # n f64

    def lookup(self, packed: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        """(found, index) for packed keys."""
        index = np.searchsorted(self.keys, packed)
        index = np.minimum(index, max(len(self.keys) - 1, 0))
        found = (self.keys[index] == packed) if len(self.keys) else np.zeros(len(packed), dtype=bool)
        return found, index


def merge_per_voxel(points: np.ndarray, normals: np.ndarray, weights: np.ndarray, voxel: float):
    """Weighted mean position and normal and summed weight per voxel, by key; drops cancelling normals."""
    keys = pack(np.floor(points / voxel).astype(np.int64))
    unique, inverse = np.unique(keys, return_inverse=True)
    weight = np.bincount(inverse, weights, minlength=len(unique))
    position = np.column_stack([np.bincount(inverse, weights * points[:, axis], minlength=len(unique)) for axis in range(3)])
    normal = np.column_stack([np.bincount(inverse, weights * normals[:, axis], minlength=len(unique)) for axis in range(3)])
    norm = np.linalg.norm(normal, axis=1)
    keep = (weight > 0.0) & (norm > 1e-9 * np.maximum(weight, 1e-300))
    return unique[keep], position[keep] / weight[keep, None], normal[keep] / norm[keep, None], weight[keep]


def integrate(points: np.ndarray, normals: np.ndarray, weights: np.ndarray, voxel: float,
              settings: TsdfSettings = TsdfSettings()) -> SparseTsdf:
    """The TSDF of oriented, weighted points (anchor frame) on the anchor's grid of ``voxel``."""
    truncation = settings.truncation_voxels * voxel
    lateral = settings.lateral_voxels * voxel
    points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
    if len(points) == 0:
        return SparseTsdf(voxel, truncation, np.zeros(0, np.int64), np.zeros(0), np.zeros(0))
    sample_keys, positions, sample_normals, sample_weights = merge_per_voxel(
        points, np.asarray(normals, dtype=np.float64), np.asarray(weights, dtype=np.float64), voxel)

    reach = np.hypot(settings.truncation_voxels, settings.lateral_voxels) + np.sqrt(3.0) / 2.0 + 1e-9
    span = int(np.ceil(reach))
    grid = np.arange(-span, span + 1)
    offsets = np.stack(np.meshgrid(grid, grid, grid, indexing="ij"), axis=-1).reshape(-1, 3)
    offsets = offsets[np.linalg.norm(offsets, axis=1) <= reach]
    offset_keys = packed_offset(offsets)
    sample_cells = unpack(sample_keys)

    target_parts, value_parts, weight_parts = [], [], []
    for start in range(0, len(sample_keys), settings.chunk):
        stop = min(start + settings.chunk, len(sample_keys))
        centres = ((sample_cells[start:stop, None, :] + offsets[None, :, :]) + 0.5) * voxel  # c × o × 3
        relative = centres - positions[start:stop, None, :]
        normal = sample_normals[start:stop, None, :]
        along = np.sum(relative * normal, axis=2)
        beside = np.linalg.norm(relative - along[:, :, None] * normal, axis=2)
        keep = (np.abs(along) <= truncation) & (beside < lateral)
        rows, columns = np.nonzero(keep)
        target_parts.append(sample_keys[start:stop][rows] + offset_keys[columns])
        value_parts.append(along[rows, columns])
        weight_parts.append(sample_weights[start:stop][rows] * (1.0 - beside[rows, columns] / lateral))

    targets = np.concatenate(target_parts)
    unique, inverse = np.unique(targets, return_inverse=True)
    weights_sum = np.bincount(inverse, np.concatenate(weight_parts), minlength=len(unique))
    values = np.bincount(inverse, np.concatenate(weight_parts) * np.concatenate(value_parts), minlength=len(unique))
    keep = weights_sum > 0.0
    return SparseTsdf(voxel, truncation, unique[keep], values[keep] / weights_sum[keep], weights_sum[keep])


# =====================================================================================================
# Marching cubes
# =====================================================================================================

_CORNER_OFFSETS = np.array([(dx, dy, dz) for dx in (0, 1) for dy in (0, 1) for dz in (0, 1)], dtype=np.int64)
_AXES = np.eye(3, dtype=np.int64)


def extract_mesh(tsdf: SparseTsdf, settings: TsdfSettings = TsdfSettings()) -> tuple[np.ndarray, np.ndarray]:
    """Marching cubes over the seen voxels: ``(positions n × 3 f64, triangles m × 3 i64)`` in the anchor frame.

    Triangles wind counter-clockwise seen from the positive side (their normal points where the normals
    of the points faced). Vertices are ordered by their grid edge, triangles by their cube and then as
    scikit-image emits them.
    """
    from skimage.measure import marching_cubes

    empty = (np.zeros((0, 3)), np.zeros((0, 3), dtype=np.int64))
    if len(tsdf.keys) == 0:
        return empty
    size = settings.block_voxels
    cells = unpack(tsdf.keys)

    # Every voxel goes into the block it's in, and into the blocks below whose last layer it is.
    members_block, members_local, members_value = [], [], []
    for corner in _CORNER_OFFSETS:
        block = np.floor_divide(cells, size) - corner
        local = cells - block * size
        valid = np.all(local <= size, axis=1)
        members_block.append(block[valid])
        members_local.append(local[valid])
        members_value.append(tsdf.sdf[valid])
    blocks = np.concatenate(members_block)
    locals_ = np.concatenate(members_local)
    values = np.concatenate(members_value)
    block_keys = pack(blocks)
    order = np.argsort(block_keys, kind="stable")
    block_keys, blocks, locals_, values = block_keys[order], blocks[order], locals_[order], values[order]
    starts = np.flatnonzero(np.r_[True, block_keys[1:] != block_keys[:-1]])
    ends = np.r_[starts[1:], len(block_keys)]

    triangle_edges = []  # per block: m × 3 × 4 (global low corner x, y, z; axis 0–2, 3 for a corner, 4 inside a cube)
    inside_rows, inside_points = [], []  # vertices inside a cube: their key row and grid position
    for start, end in zip(starts, ends):
        volume = np.full((size + 1,) * 3, np.nan)
        local = locals_[start:end]
        volume[local[:, 0], local[:, 1], local[:, 2]] = values[start:end]
        seen = np.isfinite(volume)
        cube_seen = np.ones((size,) * 3, dtype=bool)
        for dx, dy, dz in _CORNER_OFFSETS:
            cube_seen &= seen[dx:dx + size, dy:dy + size, dz:dz + size]
        if not cube_seen.any():
            continue
        filled = np.where(seen, volume, tsdf.truncation)
        if filled.min() > 0.0 or filled.max() < 0.0:
            continue
        with warnings.catch_warnings():  # scikit-image 0.26 sets array shapes, which NumPy 2.5 deprecates
            warnings.simplefilter("ignore", DeprecationWarning)
            vertices, faces, _, _ = marching_cubes(filled, level=0.0, allow_degenerate=False, method="lewiner")
        if len(faces) == 0:
            continue
        corners = vertices[faces]  # m × 3 × 3
        cube = np.clip(np.floor(corners.min(axis=1)).astype(np.int64), 0, size - 1)
        faces = faces[cube_seen[cube[:, 0], cube[:, 1], cube[:, 2]]]
        if len(faces) == 0:
            continue
        low = np.floor(vertices).astype(np.int64)
        fractional = (vertices - low) > 1e-9
        axis = np.where(fractional.any(axis=1), np.argmax(fractional, axis=1), 3)
        # Lewiner's method adds a vertex inside the cube in some ambiguous cases: it's keyed by its cube (each
        # cube is in one block only) and keeps scikit-image's position, float32 within the block. Blocks are
        # fixed on the anchor's grid, so the same cube always gets the same position.
        inside = fractional.sum(axis=1) > 1
        axis[inside] = 4
        low[inside] = np.clip(low[inside], 0, size - 1)
        edge = np.column_stack([low + blocks[start] * size, axis])
        if inside.any():
            inside_rows.append(edge[inside])
            inside_points.append(vertices[inside].astype(np.float64) + blocks[start] * size)
        triangle_edges.append(edge[faces])

    if not triangle_edges:
        return empty
    edges = np.concatenate(triangle_edges).reshape(-1, 4)
    unique, inverse = np.unique(edges, axis=0, return_inverse=True)
    triangles = inverse.reshape(-1, 3).astype(np.int64)

    low = unique[:, :3]
    axis = unique[:, 3]
    positions = (low + 0.5) * tsdf.voxel
    on_edge = np.flatnonzero(axis < 3)
    if len(on_edge):
        step = _AXES[axis[on_edge]]
        found_low, index_low = tsdf.lookup(pack(low[on_edge]))
        found_high, index_high = tsdf.lookup(pack(low[on_edge] + step))
        if not (found_low.all() and found_high.all()):
            raise RuntimeError("marching cubes used an unseen voxel")
        first, second = tsdf.sdf[index_low], tsdf.sdf[index_high]
        fraction = first / (first - second)
        positions[on_edge] = (low[on_edge] + 0.5 + fraction[:, None] * step) * tsdf.voxel
    if inside_rows:
        rows, points = np.concatenate(inside_rows), np.concatenate(inside_points)
        keys, first = np.unique(rows, axis=0, return_index=True)
        if len(keys) != len(np.unique(np.column_stack([rows, points]), axis=0)):
            raise RuntimeError("marching cubes placed two vertices inside one cube")
        point_of = {tuple(key): points[i] for key, i in zip(keys.tolist(), first)}
        for index in np.flatnonzero(axis == 4):
            positions[index] = (point_of[tuple(unique[index].tolist())] + 0.5) * tsdf.voxel

    degenerate = ((triangles[:, 0] == triangles[:, 1]) | (triangles[:, 1] == triangles[:, 2])
                  | (triangles[:, 0] == triangles[:, 2]))
    # scikit-image (gradient "descent") winds triangles counter-clockwise seen from the higher values.
    return positions, triangles[~degenerate]
