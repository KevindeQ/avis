"""Classes on faces (04b §8.2, D-253; 04a §5).

- **Vote**: each face takes a majority vote of the labelled static points within one voxel of its centroid,
  each point weighted like the TSDF (``cos θ / r²``). A face with no labelled point that near, where the mesh
  reaches past its points (the TSDF writes ``lateral_voxels`` beside each one), takes the vote within
  ``reach_voxels`` instead. Movable classes don't vote (their points should be
  gone; a leftover isn't the static mesh). No votes, or a winner under half of them, is ``unknown``; equal
  weights go by a fixed priority that puts obstacle classes first (structures, street furniture,
  vegetation, then other ground, then driving surfaces), so a doubtful face never becomes ground by accident.
- **Geometric fallback** for ``unknown`` faces: ground if it's flat (at most the slope limit), low (its
  height within ``low_m`` plus ``low_grade`` of the distance from the nearest trajectory position's height)
  and near (within ``near_m`` of the trajectory, horizontally), otherwise an obstacle. A ground face keeps
  ``unknown``, which the World reads as ground when flat (04a §6.3); a flat obstacle face becomes
  ``other_static_object``, since an ``unknown`` flat face would read as ground; a steep one keeps
  ``unknown``, an obstacle by its slope. Without labels at all (``from_geometry``), geometric ground is
  ``road``, the drivable surface of 04b §2.5's fallback.
- **Filled faces** (holes, 18.6) take the class of the faces around them: the most common class among
  their edge neighbours that have one, repeated inwards until every fill has one.
- The slope limit itself isn't applied here: the World makes steep ground-class faces obstacles (04a §5).
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from avis_world.class_table import ClassTable
from avis_world.mesh import FILLED, TileMesh, _edges, slopes_deg

GROUP_PRIORITY = ("structure", "street_furniture", "vegetation", "other_ground", "driving_surface", "fallback")


@dataclass(frozen=True)
class SemanticsSettings:
    min_share: float = 0.5  # a winner under this share of the votes is unknown
    reach_voxels: float = 4.0  # the vote's radius for a face with no point within one voxel (the TSDF's reach + 1)
    near_m: float = 30.0  # the geometric fallback's "near the trajectory", horizontally
    low_m: float = 1.0  # its "low": within this of the trajectory's height …
    low_grade: float = 0.05  # … plus this much per metre of distance from it

    def as_dict(self) -> dict:
        return {"vote_radius": "1 voxel", "vote_radius_without_points": f"{self.reach_voxels:g} voxels", "weights": "as the TSDF", "min_share": self.min_share,
                "tie_priority": list(GROUP_PRIORITY), "fallback": {"near_m": self.near_m, "low_m": self.low_m,
                                                                   "low_grade": self.low_grade}}


def priority_ranks(table: ClassTable) -> np.ndarray:
    """Rank per class id (lower wins a tie): by group as ``GROUP_PRIORITY``, then by id; 255 for no class."""
    ranks = np.full(256, 255, dtype=np.int64)
    ordered = sorted((info for info in table.classes if info.group in GROUP_PRIORITY),
                     key=lambda info: (GROUP_PRIORITY.index(info.group), info.id))
    for rank, info in enumerate(ordered):
        ranks[info.id] = rank
    return ranks


@dataclass
class VoteReport:
    voted: int = 0
    unknown: int = 0
    ties: int = 0
    without_points: np.ndarray | None = None  # per face: no voting point within the radius (not in as_dict)

    def as_dict(self) -> dict:
        return {"voted": self.voted, "unknown": self.unknown, "ties": self.ties}


def vote(face_centroids: np.ndarray, radius: float, points: np.ndarray, classes: np.ndarray, weights: np.ndarray,
         table: ClassTable, settings: SemanticsSettings = SemanticsSettings()) -> tuple[np.ndarray, VoteReport]:
    """The class of each face by the weighted vote of the labelled points within ``radius`` of its centroid."""
    from scipy.spatial import cKDTree

    report = VoteReport()
    result = np.zeros(len(face_centroids), dtype=np.uint8)
    ranks = priority_ranks(table)
    votes = ranks[classes.astype(np.int64)] < 255  # movable classes and ids outside the table don't vote
    points, classes, weights = points[votes], classes[votes].astype(np.int64), weights[votes]
    report.without_points = np.ones(len(face_centroids), dtype=bool)
    if len(points) == 0 or len(face_centroids) == 0:
        report.unknown = len(face_centroids)
        return result, report
    neighbours = cKDTree(points).query_ball_point(face_centroids, radius)
    counts = np.fromiter((len(n) for n in neighbours), dtype=np.int64, count=len(neighbours))
    report.without_points = counts == 0
    if counts.sum() == 0:
        report.unknown = len(face_centroids)
        return result, report
    faces = np.repeat(np.arange(len(face_centroids)), counts)
    members = np.fromiter((i for n in neighbours for i in sorted(n)), dtype=np.int64, count=int(counts.sum()))
    keys = faces * 256 + classes[members]
    unique, inverse = np.unique(keys, return_inverse=True)
    totals = np.bincount(inverse, weights[members], minlength=len(unique))
    face_of, class_of = unique // 256, unique % 256
    # Per face: the largest weight, then the best rank
    order = np.lexsort((ranks[class_of], -totals, face_of))
    starts = np.flatnonzero(np.r_[True, face_of[order][1:] != face_of[order][:-1]])
    first = order[starts]
    face_total = np.bincount(face_of, totals, minlength=len(face_centroids))
    winners = face_of[first]
    share = totals[first] / face_total[winners]
    accepted = share >= settings.min_share
    result[winners[accepted]] = class_of[first][accepted]
    # Ties: a runner-up of the same face with the same weight as the winner
    runner = order[np.minimum(starts + 1, len(order) - 1)]
    report.ties = int(np.count_nonzero((starts + 1 < len(order)) & (face_of[runner] == winners)
                                       & (totals[runner] == totals[first])))
    report.voted = int(np.count_nonzero(accepted))
    report.unknown = int(len(face_centroids) - report.voted)
    return result, report


def geometric_ground(mesh: TileMesh, trajectory: np.ndarray, slope_limit_deg: float,
                     settings: SemanticsSettings = SemanticsSettings()) -> np.ndarray:
    """Per face: flat, low and near the trajectory (``trajectory`` in the tile's anchor frame)."""
    from scipy.spatial import cKDTree

    if len(mesh.triangles) == 0 or len(trajectory) == 0:
        return np.zeros(len(mesh.triangles), dtype=bool)
    centroids = mesh.positions[mesh.triangles].mean(axis=1)
    distance, nearest = cKDTree(trajectory[:, :2]).query(centroids[:, :2])
    flat = slopes_deg(mesh.positions, mesh.triangles) <= slope_limit_deg
    low = np.abs(centroids[:, 2] - trajectory[nearest, 2]) <= settings.low_m + settings.low_grade * distance
    return flat & low & (distance <= settings.near_m)


def fill_classes_from_neighbours(triangles: np.ndarray, classes: np.ndarray, filled: np.ndarray) -> np.ndarray:
    """Filled faces take the most common class of their edge neighbours that have one, ``unknown`` not counting
    (lowest id on a tie),
    repeated inwards; a fill with no classed neighbour at all keeps its class."""
    classes = classes.copy()
    pending = filled.copy()
    if not pending.any():
        return classes
    edges = np.sort(_edges(triangles), axis=1)
    keys = edges[:, 0] * np.int64(triangles.max() + 1) + edges[:, 1]
    order = np.argsort(keys, kind="stable")
    sorted_keys = keys[order]
    same = np.flatnonzero(sorted_keys[1:] == sorted_keys[:-1])
    first, second = order[same] // 3, order[same + 1] // 3  # faces sharing an edge
    pairs = np.concatenate([np.column_stack([first, second]), np.column_stack([second, first])])
    while pending.any():
        known = ~pending[pairs[:, 1]] & (classes[pairs[:, 1]] != 0)  # neighbours with a class (not unknown)
        candidates = pairs[known & pending[pairs[:, 0]]]
        if len(candidates) == 0:
            break
        keys = candidates[:, 0] * 256 + classes[candidates[:, 1]].astype(np.int64)
        unique, counts = np.unique(keys, return_counts=True)
        face, value = unique // 256, unique % 256
        order = np.lexsort((value, -counts, face))
        best = order[np.r_[True, face[order][1:] != face[order][:-1]]]
        classes[face[best]] = value[best]
        pending[face[best]] = False
    return classes


def classify_tile(mesh: TileMesh, points: np.ndarray | None, classes: np.ndarray | None, weights: np.ndarray | None,
                  trajectory: np.ndarray, table: ClassTable, settings: SemanticsSettings = SemanticsSettings()) -> dict:
    """Sets ``mesh.classes``; ``points`` (anchor frame) None for the geometry-only fallback. Returns statistics."""
    unknown, road = table.id_of("unknown"), table.id_of("road")
    flat_obstacle = table.id_of("other_static_object")
    filled = (mesh.flags & FILLED) > 0
    statistics = {}
    if points is not None:
        centroids = mesh.positions[mesh.triangles].mean(axis=1)
        face_classes, report = vote(centroids, mesh.voxel, points, classes, weights, table, settings)
        beyond = np.flatnonzero(report.without_points)
        if len(beyond):
            far_classes, far = vote(centroids[beyond], settings.reach_voxels * mesh.voxel, points, classes, weights,
                                    table, settings)
            face_classes[beyond] = far_classes
            report.voted += far.voted
            report.unknown -= far.voted
        face_classes[filled] = unknown
        statistics.update(report.as_dict())
    else:
        face_classes = np.full(len(mesh.triangles), unknown, dtype=np.uint8)
    face_classes = fill_classes_from_neighbours(mesh.triangles, face_classes, filled & (face_classes == unknown))

    fallback = face_classes == unknown
    ground = geometric_ground(mesh, trajectory, table.slope_limit_deg, settings)
    flat = slopes_deg(mesh.positions, mesh.triangles) <= table.slope_limit_deg
    if points is None:
        face_classes[fallback & ground] = road
    face_classes[fallback & ~ground & flat] = flat_obstacle
    statistics["fallback_ground"] = int(np.count_nonzero(fallback & ground))
    statistics["fallback_obstacle"] = int(np.count_nonzero(fallback & ~ground))
    mesh.classes = face_classes
    return statistics
