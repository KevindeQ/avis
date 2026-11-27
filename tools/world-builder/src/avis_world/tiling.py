"""Leaf tiles in their anchor frames (04a §3.2, §3.5; 04b §7).

A ``TileFrame`` is one level-20 tile seen from its level-16 anchor cell's frame: its four border planes
(the vertical planes of 04a §3.5, built once in ``f64`` ECEF from the cell id and moved into the anchor
frame), its corners and its origin. Every tile of one anchor uses the same transform, so tiles sharing an
edge in one anchor see bit-identical planes.

Signs: a border plane's ``inward`` sign makes its signed distance positive inside the tile. A tile owns
the points on its west and north borders, not those on its east and south ones (``owning_tile_ecef``).
"""

from __future__ import annotations

from dataclasses import dataclass
from functools import lru_cache

import numpy as np

from avis_world.geo import (
    ANCHOR_LEVEL, LEAF_LEVEL, BorderPlane, CellId, RigidTransform, anchor_frame, anchor_to_run, cell_centre_geodetic,
    tile_border_planes, tile_corners_ecef, to_ecef, owning_tile,
)

SIDES = ("west", "east", "north", "south")
INWARD = (-1.0, 1.0, 1.0, -1.0)  # sign of each border plane's signed distance inside the tile


@dataclass(frozen=True)
class Plane:
    """A border plane in an anchor frame: ``distance(p) = normal · (p − point)``, the ECEF plane's sign."""

    point: np.ndarray
    normal: np.ndarray

    def distance(self, points) -> np.ndarray:
        return (np.asarray(points, dtype=np.float64) - self.point) @ self.normal


def _plane_in(plane: BorderPlane, ecef_to_anchor: RigidTransform) -> Plane:
    return Plane(ecef_to_anchor.apply(plane.point), ecef_to_anchor.apply_direction(plane.normal))


@lru_cache(maxsize=64)
def ecef_to_anchor(anchor: CellId) -> RigidTransform:
    return anchor_frame(anchor).inverse()


@lru_cache(maxsize=256)
def between_anchors(source: CellId, target: CellId) -> RigidTransform | None:
    """Source anchor frame → target anchor frame; None when they're the same frame (no rounding)."""
    return None if source == target else anchor_to_run(source, target)


def move_points(points: np.ndarray, source: CellId, target: CellId) -> np.ndarray:
    transform = between_anchors(source, target)
    return points if transform is None else transform.apply(points)


def move_directions(directions: np.ndarray, source: CellId, target: CellId) -> np.ndarray:
    transform = between_anchors(source, target)
    return directions if transform is None else transform.apply_direction(directions)


@dataclass(frozen=True)
class TileFrame:
    tile: CellId
    anchor: CellId
    planes: tuple[Plane, Plane, Plane, Plane]  # west, east, north, south, in the anchor frame
    corners: np.ndarray  # 4 × 3, south-west, south-east, north-east, north-west, anchor frame
    origin: np.ndarray  # the tile's centre on the ellipsoid, anchor frame: f32 vertices are relative to it

    def inward(self, points) -> np.ndarray:
        """n × 4 signed distances into the tile, one column per side (all ≥ 0 inside)."""
        points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
        return np.column_stack([sign * plane.distance(points) for sign, plane in zip(INWARD, self.planes)])

    def near(self, points, margin: float) -> np.ndarray:
        """The points within ``margin`` of the tile (inside, or outside by at most ``margin`` on every side)."""
        return np.all(self.inward(points) >= -margin, axis=1)

    def owns(self, points) -> np.ndarray:
        """The points the tile owns: on or inside its west and north borders, strictly inside its east and south."""
        distances = np.column_stack([plane.distance(np.asarray(points, dtype=np.float64).reshape(-1, 3)) for plane in self.planes])
        return (distances[:, 0] <= 0.0) & (distances[:, 1] > 0.0) & (distances[:, 2] >= 0.0) & (distances[:, 3] < 0.0)

    def distance_xy(self, points) -> np.ndarray:
        """Horizontal distance (anchor x, y) from each point to the tile's footprint; 0 inside."""
        return polygon_distance_xy(np.asarray(points, dtype=np.float64).reshape(-1, 3)[:, :2], self.corners[:, :2])


@lru_cache(maxsize=4096)
def tile_frame(tile: CellId) -> TileFrame:
    if not ANCHOR_LEVEL <= tile.level <= LEAF_LEVEL:
        raise ValueError(f"{tile} is not a tile of levels {ANCHOR_LEVEL} to {LEAF_LEVEL}")
    anchor = tile.ancestor(ANCHOR_LEVEL)
    to_anchor = ecef_to_anchor(anchor)
    planes = tuple(_plane_in(plane, to_anchor) for plane in tile_border_planes(tile))
    return TileFrame(tile, anchor, planes, to_anchor.apply(tile_corners_ecef(tile)),
                     to_anchor.apply(to_ecef(cell_centre_geodetic(tile))))


def polygon_distance_xy(points: np.ndarray, polygon: np.ndarray) -> np.ndarray:
    """Distance from 2D points to a convex polygon given counter-clockwise; 0 inside or on it."""
    count = len(polygon)
    inside = np.ones(len(points), dtype=bool)
    nearest = np.full(len(points), np.inf)
    for i in range(count):
        a, b = polygon[i], polygon[(i + 1) % count]
        edge = b - a
        relative = points - a
        inside &= (edge[0] * relative[:, 1] - edge[1] * relative[:, 0]) >= 0.0
        t = np.clip(relative @ edge / (edge @ edge), 0.0, 1.0)
        nearest = np.minimum(nearest, np.linalg.norm(relative - t[:, None] * edge, axis=1))
    return np.where(inside, 0.0, nearest)


def neighbours(tile: CellId) -> list[CellId]:
    """The eight tiles around ``tile`` at its level (fewer at the Mercator square's top and bottom rows)."""
    side = 1 << tile.level
    found = []
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            y = tile.y + dy
            if (dx, dy) != (0, 0) and 0 <= y < side:
                found.append(CellId.from_xyz(tile.level, (tile.x + dx) % side, y))
    return found


def edge_neighbour(tile: CellId, side: str) -> CellId | None:
    level, x, y = tile.level, tile.x, tile.y
    count = 1 << level
    if side == "west":
        return CellId.from_xyz(level, (x - 1) % count, y)
    if side == "east":
        return CellId.from_xyz(level, (x + 1) % count, y)
    if side == "north":
        return CellId.from_xyz(level, x, y - 1) if y > 0 else None
    return CellId.from_xyz(level, x, y + 1) if y < count - 1 else None


OPPOSITE = {"west": "east", "east": "west", "north": "south", "south": "north"}


def owned_tiles(points: np.ndarray, frame_anchor: CellId, sample_m: float = 5.0) -> dict[CellId, np.ndarray]:
    """The leaf tiles owning the points (given in ``frame_anchor``'s frame), with the indices each owns, by id.

    Candidates come from the owner of one point per ``sample_m`` square and their neighbours (a tile is
    about 25 m across, so no owner is missed); each candidate then claims its points with its planes.
    """
    points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
    if len(points) == 0:
        return {}
    squares = np.floor(points[:, :2] / sample_m).astype(np.int64)
    _, first = np.unique(squares, axis=0, return_index=True)
    candidates: set[CellId] = set()
    for index in np.sort(first):
        found = owning_tile(points[index], frame_anchor)
        candidates.add(found)
        candidates.update(neighbours(found))
    owned: dict[CellId, np.ndarray] = {}
    remaining = np.ones(len(points), dtype=bool)
    for tile in sorted(candidates):
        frame = tile_frame(tile)
        local = move_points(points, frame_anchor, frame.anchor)
        low, high = frame.corners.min(axis=0) - 1.0, frame.corners.max(axis=0) + 1.0
        box = np.flatnonzero(remaining & np.all((local[:, :2] >= low[:2]) & (local[:, :2] <= high[:2]), axis=1))
        mine = box[frame.owns(local[box])]
        if len(mine):
            owned[tile] = mine
            remaining[mine] = False
    if remaining.any():  # never expected: a point no candidate owns
        for index in np.flatnonzero(remaining):
            tile = owning_tile(points[index], frame_anchor)
            owned[tile] = np.sort(np.append(owned.get(tile, np.zeros(0, np.int64)), index))
    return dict(sorted(owned.items()))
