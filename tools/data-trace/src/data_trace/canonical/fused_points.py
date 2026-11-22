"""
Turns provided fused points into point tiles (04 §4.6): merged across source files, deduplicated on a 2 cm voxel grid,
split into 25.6 m XY tiles. Sources are added one at a time and binned to disk per tile, so a whole sequence's points
never have to be in memory together.
"""

from collections.abc import Iterator
from pathlib import Path
import shutil

import numpy as np
from scipy.spatial import cKDTree

from data_trace.formats.format_point_tiles import TILE_SIZE_M, VOXEL_SIZE_M, PointTile, progressive_order

WORK_DTYPE = np.dtype([
    ("position", "<f8", 3), ("normal", "<f4", 3), ("colour", "u1", 3), ("label", "u1"), ("confidence", "<f4")])
NORMAL_NEIGHBOURS = 16


def estimate_normals(positions: np.ndarray, neighbours: int = NORMAL_NEIGHBOURS) -> np.ndarray:
    """
    Unit normals by PCA over each point's nearest neighbours, oriented upwards (z ≥ 0; on vertical surfaces x ≥ 0, then
    y ≥ 0), so the result doesn't depend on the order of the points
    """
    count = len(positions)
    if count == 0:
        return np.zeros((0, 3))
    if count < 3:
        return np.tile([0.0, 0.0, 1.0], (count, 1))
    centred_positions = positions - positions.mean(axis=0)
    tree = cKDTree(centred_positions)
    _, neighbour_indices = tree.query(centred_positions, k=min(neighbours, count))
    normals = np.empty((count, 3))
    chunk = 200_000
    for start in range(0, count, chunk):
        groups = centred_positions[neighbour_indices[start:start + chunk]]
        centred = groups - groups.mean(axis=1, keepdims=True)
        covariance = np.einsum("nki,nkj->nij", centred, centred)
        _, vectors = np.linalg.eigh(covariance)
        normals[start:start + chunk] = vectors[:, :, 0]
    flip = (normals[:, 2] < -1e-9) | ((np.abs(normals[:, 2]) <= 1e-9) & (
        (normals[:, 0] < -1e-9) | ((np.abs(normals[:, 0]) <= 1e-9) & (normals[:, 1] < 0))))
    normals[flip] = -normals[flip]
    return normals


def deduplicate(points: np.ndarray, voxel_size: float = VOXEL_SIZE_M) -> np.ndarray:
    """
    One point per voxel of the global grid: the one with the highest confidence, then the lowest x, y, z
    """
    if len(points) == 0:
        return points
    voxels = np.floor(points["position"] / voxel_size).astype(np.int64)
    position = points["position"]
    order = np.lexsort((position[:, 2], position[:, 1], position[:, 0], -points["confidence"],
                        voxels[:, 2], voxels[:, 1], voxels[:, 0]))
    sorted_voxels = voxels[order]
    first = np.ones(len(order), dtype=bool)
    first[1:] = np.any(sorted_voxels[1:] != sorted_voxels[:-1], axis=1)
    return points[order[first]]


class FusedPointTiler:
    def __init__(self, work_directory: Path, tile_size: float = TILE_SIZE_M):
        self._work = work_directory
        self._tile_size = tile_size
        if self._work.exists():
            shutil.rmtree(self._work)
        self._work.mkdir(parents=True)
        self._tiles: set[tuple[int, int]] = set()

    def add(self, positions: np.ndarray, colours: np.ndarray, labels: np.ndarray, confidence: np.ndarray,
            normals: np.ndarray | None = None):
        """
        Adds one source's points (positions in the pack's geo frame). Normals are estimated from this source's points
        when not given.
        """
        points = np.zeros(len(positions), dtype=WORK_DTYPE)
        points["position"] = positions
        points["normal"] = estimate_normals(positions) if normals is None else normals
        points["colour"] = colours
        points["label"] = labels
        points["confidence"] = confidence

        tiles = np.floor(positions[:, :2] / self._tile_size).astype(np.int64)
        order = np.lexsort((tiles[:, 0], tiles[:, 1]))
        tiles, points = tiles[order], points[order]
        boundaries = np.flatnonzero(np.any(tiles[1:] != tiles[:-1], axis=1)) + 1
        for start, end in zip(np.concatenate([[0], boundaries]), np.concatenate([boundaries, [len(points)]])):
            if start == end:
                continue
            key = (int(tiles[start, 0]), int(tiles[start, 1]))
            self._tiles.add(key)
            with open(self._path(key), "ab") as file:
                file.write(points[start:end].tobytes())

    def tiles(self) -> Iterator[PointTile]:
        """
        The tiles in (tile_y, tile_x) order; removes the work directory when done
        """
        for tile_x, tile_y in sorted(self._tiles, key=lambda key: (key[1], key[0])):
            points = deduplicate(np.fromfile(self._path((tile_x, tile_y)), dtype=WORK_DTYPE))
            order = progressive_order(points["position"], tile_size=self._tile_size)
            points = points[order]
            yield PointTile(tile_x=tile_x, tile_y=tile_y, positions=points["position"], colours=points["colour"],
                            labels=points["label"], normals=points["normal"].astype(np.float64))
        shutil.rmtree(self._work, ignore_errors=True)

    def _path(self, key: tuple[int, int]) -> Path:
        return self._work / f"{key[0]}_{key[1]}.bin"
