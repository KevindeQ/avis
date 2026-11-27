"""Removal of what moves and what could move (04b §5, D-268): points in movable boxes, and free-space carving.

**Boxes.** A point is in a box when it's inside the box grown by ``margin_m`` on its sides and top. The
bottom is raised by ``ground_clearance_m`` instead, so the road around and under a car stays. A sweep
point is tested against the boxes at the sweep's time: static objects always, a dynamic object
interpolated between its two samples around that time (position linearly, rotation by slerp) when they
are at most ``MAX_BOX_GAP_NS`` apart, or its first or last sample within ``BOX_END_TOLERANCE_NS``. A
fused point has no time, so it's tested against every box of every object.

**Free-space carving.** A point is transient when rays pass through its voxel: at least ``min_rays``
rays from at least ``min_sweeps`` sweeps (04b §6.2). A sweep point counts only rays of later sweeps; a
fused point every ray. A ray is the segment from the sensor to its return, from ``ray_start_m`` on, and
stops short of the return by ``max(end_margin_m, end_margin_fraction × range)`` so the surface it hit and
the ground it grazes just before aren't carved, and at ``max_range_m``. It's sampled every half voxel;
a voxel counts a ray once. Carving runs per XY tile of ``tile_size_m``, over the sweeps that reach the
tile, in timestamp order. Every count is an integer, so the result doesn't depend on any order.
"""

from __future__ import annotations

from collections.abc import Iterable, Sequence
from dataclasses import asdict, dataclass

import numpy as np
from scipy.spatial import cKDTree

from avis_world.actors import BoxState, box_state, object_tracks
from avis_world.geo import RigidTransform, matrix_to_quaternion, quaternion_to_matrix, slerp

MAX_BOX_GAP_NS = 1_000_000_000
BOX_END_TOLERANCE_NS = 100_000_000
TIMELESS = np.iinfo(np.int64).min  # the time of a point that has none (fused points): every ray is later

KEPT, IN_BOX, CARVED = 0, 1, 2  # removal reasons, as bits


@dataclass(frozen=True)
class BoxSettings:
    margin_m: float = 0.2
    ground_clearance_m: float = 0.1


@dataclass(frozen=True)
class CarvingSettings:
    voxel_m: float = 0.1
    min_rays: int = 3
    min_sweeps: int = 2
    ray_start_m: float = 1.0
    end_margin_m: float = 0.3
    end_margin_fraction: float = 0.1
    max_range_m: float = 50.0
    tile_size_m: float = 25.6
    max_samples: int = 4_000_000  # per batch of rays, to bound memory

    def as_dict(self) -> dict:
        settings = asdict(self)
        del settings["max_samples"]
        return settings


def movable_class_ids(spec, class_table) -> set[int]:
    """``default`` is the class table's movable classes (04a §5); otherwise a list of class names."""
    if spec == "default":
        return {info.id for info in class_table.classes if info.movable}
    if not isinstance(spec, (list, tuple)):
        raise ValueError(f"movable_classes must be default or a list of class names, not {spec!r}")
    ids = set()
    for name in spec:
        info = class_table.find_name(str(name))
        if info is None:
            raise ValueError(f"movable_classes names {name!r}, which isn't in the class table")
        ids.add(info.id)
    return ids


# ---------------------------------------------------------------------------------------------------
# Boxes


class BoxTimeline:
    """The movable objects' boxes in the working frame, at any time."""

    def __init__(self, boxes, movable: set[int], geo_to_working: RigidTransform):
        self.static: list[BoxState] = []
        self.tracks: list[tuple[np.ndarray, list[BoxState], np.ndarray]] = []  # times, states, quaternions
        tracks = object_tracks(boxes)
        for box in sorted(boxes.objects, key=lambda box: box.object_id):
            if box.class_id not in movable:
                continue
            samples = tracks.get(box.object_id, []) if box.dynamic else []
            if not samples:
                self.static.append(box_state(box.pose, geo_to_working))
                continue
            states = [box_state(pose, geo_to_working) for _, pose in samples]
            self.tracks.append((np.array([time for time, _ in samples], dtype=np.int64), states,
                                np.array([matrix_to_quaternion(state.rotation) for state in states])))

    def every_box(self) -> list[BoxState]:
        return self.static + [state for _, states, _ in self.tracks for state in states]

    def at(self, time_ns: int) -> list[BoxState]:
        result = list(self.static)
        for times, states, quaternions in self.tracks:
            state = _track_at(times, states, quaternions, time_ns)
            if state is not None:
                result.append(state)
        return result


def _track_at(times, states, quaternions, time_ns) -> BoxState | None:
    if time_ns <= times[0]:
        return states[0] if times[0] - time_ns <= BOX_END_TOLERANCE_NS else None
    if time_ns >= times[-1]:
        return states[-1] if time_ns - times[-1] <= BOX_END_TOLERANCE_NS else None
    after = int(np.searchsorted(times, time_ns, side="right"))
    before = after - 1
    span = int(times[after] - times[before])
    if span > MAX_BOX_GAP_NS:
        return None
    fraction = (time_ns - int(times[before])) / span
    first, second = states[before], states[after]
    return BoxState(center=first.center + fraction * (second.center - first.center),
                    rotation=quaternion_to_matrix(slerp(quaternions[before], quaternions[after], fraction)),
                    extent=first.extent)


def points_in_boxes(points: np.ndarray, boxes: Sequence[BoxState], settings: BoxSettings = BoxSettings(),
                    tree: cKDTree | None = None) -> np.ndarray:
    """A mask of the points inside any of the boxes (grown by the margin, raised by the ground clearance)."""
    inside = np.zeros(len(points), dtype=bool)
    if not len(points) or not boxes:
        return inside
    tree = tree if tree is not None else cKDTree(points)
    margin = settings.margin_m
    for box in boxes:
        half = box.extent / 2
        radius = float(np.linalg.norm(half + margin))
        candidates = np.asarray(tree.query_ball_point(box.center, radius), dtype=np.int64)
        if not len(candidates):
            continue
        local = (points[candidates] - box.center) @ box.rotation
        within = ((np.abs(local[:, 0]) <= half[0] + margin) & (np.abs(local[:, 1]) <= half[1] + margin)
                  & (local[:, 2] <= half[2] + margin) & (local[:, 2] >= -half[2] + settings.ground_clearance_m))
        inside[candidates[within]] = True
    return inside


# ---------------------------------------------------------------------------------------------------
# Free-space carving


@dataclass(frozen=True)
class SweepRays:
    """One sweep's rays in the working frame: the sensor's position and the returns."""

    time_ns: int
    origin: np.ndarray  # 3
    returns: np.ndarray  # m × 3


_KEY_BITS = 21
_KEY_OFFSET = 1 << (_KEY_BITS - 1)


def voxel_keys(points: np.ndarray, voxel: float) -> np.ndarray:
    cells = np.floor(points / voxel).astype(np.int64) + _KEY_OFFSET
    if cells.size and (cells.min() < 0 or cells.max() >= (1 << _KEY_BITS)):
        raise ValueError("a point is too far from the working frame's origin for carving's voxel keys")
    return (cells[:, 0] << (2 * _KEY_BITS)) | (cells[:, 1] << _KEY_BITS) | cells[:, 2]


def carve(points: np.ndarray, times_ns: np.ndarray, sweeps: Iterable[SweepRays],
          settings: CarvingSettings = CarvingSettings()) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Free-space carving of ``points`` by the rays of ``sweeps``.

    Returns the transient mask, and per point the rays and the sweeps that passed through its voxel.
    """
    sweeps = sorted(sweeps, key=lambda sweep: sweep.time_ns)
    count = len(points)
    rays = np.zeros(count, dtype=np.int64)
    seen_by = np.zeros(count, dtype=np.int64)
    if count == 0:
        return np.zeros(0, dtype=bool), rays, seen_by
    size = settings.tile_size_m
    tiles = np.floor(points[:, :2] / size).astype(np.int64)
    order = np.lexsort((tiles[:, 0], tiles[:, 1]))  # by (tile_y, tile_x)
    boundaries = np.flatnonzero(np.any(np.diff(tiles[order], axis=0) != 0, axis=1)) + 1
    for members in np.split(order, boundaries):
        tile_x, tile_y = (int(value) for value in tiles[members[0]])
        _carve_tile(points, times_ns, members, tile_x, tile_y, sweeps, settings, rays, seen_by)
    transient = (rays >= settings.min_rays) & (seen_by >= settings.min_sweeps)
    return transient, rays, seen_by


def _carve_tile(points, times_ns, members, tile_x, tile_y, sweeps, settings: CarvingSettings, rays, seen_by):
    voxel = settings.voxel_m
    keys = voxel_keys(points[members], voxel)
    order = np.argsort(keys, kind="stable")
    unique_keys, first, counts = np.unique(keys[order], return_index=True, return_counts=True)
    size = settings.tile_size_m
    low = np.array([tile_x * size - voxel, tile_y * size - voxel])
    high = low + size + 2 * voxel
    centre = (low + high) / 2
    reach = settings.max_range_m + float(np.linalg.norm(high - low)) / 2

    for sweep in sweeps:
        if np.linalg.norm(sweep.origin[:2] - centre) > reach:
            continue
        hits = _rays_through_voxels(sweep, unique_keys, low, high, settings)
        voxels = np.flatnonzero(hits)
        if not len(voxels):
            continue
        lengths = counts[voxels]
        offsets = np.repeat(first[voxels] - np.concatenate([[0], np.cumsum(lengths)[:-1]]), lengths)
        local = order[np.arange(int(lengths.sum())) + offsets]
        indices = members[local]
        earlier = times_ns[indices] < sweep.time_ns
        indices = indices[earlier]
        rays[indices] += np.repeat(hits[voxels], lengths)[earlier]
        seen_by[indices] += 1


def _rays_through_voxels(sweep: SweepRays, unique_keys, low, high, settings: CarvingSettings) -> np.ndarray:
    """Per occupied voxel of the tile, how many of the sweep's rays pass through it."""
    hits = np.zeros(len(unique_keys), dtype=np.int64)
    vectors = sweep.returns - sweep.origin
    ranges = np.linalg.norm(vectors, axis=1)
    valid = ranges > settings.ray_start_m
    vectors, ranges = vectors[valid], ranges[valid]
    if not len(ranges):
        return hits
    directions = vectors / ranges[:, None]
    start = np.full(len(ranges), settings.ray_start_m)
    end = np.minimum(ranges - np.maximum(settings.end_margin_m, settings.end_margin_fraction * ranges), settings.max_range_m)
    # Clip to the tile's XY slab
    for axis in (0, 1):
        component = directions[:, axis]
        with np.errstate(divide="ignore", invalid="ignore"):
            first = (low[axis] - sweep.origin[axis]) / component
            second = (high[axis] - sweep.origin[axis]) / component
        parallel = component == 0
        inside = (sweep.origin[axis] >= low[axis]) & (sweep.origin[axis] <= high[axis])
        enter = np.where(parallel, np.where(inside, -np.inf, np.inf), np.minimum(first, second))
        leave = np.where(parallel, np.where(inside, np.inf, -np.inf), np.maximum(first, second))
        start = np.maximum(start, enter)
        end = np.minimum(end, leave)
    # Samples sit at ray_start + k · step along every ray whatever the tile, so the tiling doesn't change them
    step = settings.voxel_m / 2
    with np.errstate(invalid="ignore"):
        first_sample = np.ceil((start - settings.ray_start_m) / step)
        last_sample = np.floor((end - settings.ray_start_m) / step)
    keep = np.isfinite(first_sample) & np.isfinite(last_sample) & (last_sample >= first_sample)
    if not np.any(keep):
        return hits
    directions = directions[keep]
    start = settings.ray_start_m + first_sample[keep] * step
    samples = (last_sample[keep] - first_sample[keep]).astype(np.int64) + 1

    pairs = []
    batch_start = 0
    cumulative = np.cumsum(samples)
    while batch_start < len(samples):
        base = cumulative[batch_start - 1] if batch_start else 0
        batch_end = int(np.searchsorted(cumulative, base + settings.max_samples, side="right"))
        batch_end = max(batch_end, batch_start + 1)
        ray_index = np.repeat(np.arange(batch_start, batch_end), samples[batch_start:batch_end])
        offsets = np.repeat(cumulative[batch_start:batch_end] - samples[batch_start:batch_end] - base, samples[batch_start:batch_end])
        distance = start[ray_index] + (np.arange(len(ray_index)) - offsets) * step
        positions = sweep.origin + directions[ray_index] * distance[:, None]
        keys = voxel_keys(positions, settings.voxel_m)
        found = np.searchsorted(unique_keys, keys)
        found = np.minimum(found, len(unique_keys) - 1)
        matched = unique_keys[found] == keys
        pairs.append(ray_index[matched] * len(unique_keys) + found[matched])
        batch_start = batch_end
    pairs = np.unique(np.concatenate(pairs))
    np.add.at(hits, pairs % len(unique_keys), 1)
    return hits
