"""Routes and spawns (04a §7, appendix E): ``recorded_drive`` from the vehicle's poses, and its spawn ``start``.

The route is in the working frame (the anchor frame of the cell where the drive starts, §4 of 04b):
a polyline resampled at a fixed spacing along the driven path with a speed hint per point, plus the
timed poses at the recorded rate, so the ``recorded_trajectory`` model can replay the drive (04 §4.5).
The default spawn ``start`` is the route's first point: the vehicle origin is on the ground, so the first
pose is on the drivable surface. The pack writer (task 18.7) writes ``routes.yaml``.
"""

from __future__ import annotations

from dataclasses import dataclass, field

import numpy as np

from avis_world.geo import CellId, matrix_to_quaternion

ROUTE_SPACING_M = 2.0
RECORDED_DRIVE = "recorded_drive"
START_SPAWN = "start"
MIN_STEP_M = 1e-6  # consecutive poses closer than this are one route point


@dataclass(frozen=True)
class TimedPose:
    time_ns: int
    position: tuple[float, float, float]
    orientation: tuple[float, float, float, float]  # (w, x, y, z), vehicle → anchor frame


@dataclass
class Route:
    name: str
    anchor: CellId
    points: np.ndarray  # n × 3 f64, n ≥ 2, no repeats in a row
    speed_hints_mps: np.ndarray | None = None  # n
    timed: list[TimedPose] = field(default_factory=list)

    def length(self) -> float:
        return float(np.linalg.norm(np.diff(self.points, axis=0), axis=1).sum())


@dataclass(frozen=True)
class Spawn:
    name: str
    on_route: str | None = None
    at_m: float = 0.0
    speed_mps: float | None = None
    # A pose spawn instead of a route spawn:
    anchor: CellId | None = None
    position: tuple[float, float, float] | None = None
    orientation: tuple[float, float, float, float] | None = None


def resample_polyline(points: np.ndarray, spacing: float) -> tuple[np.ndarray, np.ndarray]:
    """Points every ``spacing`` metres along the polyline, plus its end; returns them and their distance along it."""
    steps = np.linalg.norm(np.diff(points, axis=0), axis=1)
    distance = np.concatenate([[0.0], np.cumsum(steps)])
    total = float(distance[-1])
    stations = np.arange(0.0, total, spacing)
    if total - stations[-1] > MIN_STEP_M:
        stations = np.append(stations, total)
    else:
        stations[-1] = total
    resampled = np.column_stack([np.interp(stations, distance, points[:, axis]) for axis in range(3)])
    return resampled, stations


def make_recorded_drive(trajectory, spacing: float = ROUTE_SPACING_M) -> tuple[Route | None, list[Spawn]]:
    """``recorded_drive`` and ``start`` from a Trajectory; (None, []) when the vehicle never moved."""
    positions = trajectory.positions
    if len(positions) < 2:
        return None, []
    steps = np.linalg.norm(np.diff(positions, axis=0), axis=1)
    keep = np.concatenate([[True], steps > MIN_STEP_M])
    path = positions[keep]
    if len(path) < 2:
        return None, []

    # Speeds at the poses (central differences in time), carried to the route's points by distance along the path
    times = trajectory.times_ns.astype(np.float64) / 1e9
    speeds = np.linalg.norm(np.gradient(positions, times, axis=0), axis=1)
    distance = np.concatenate([[0.0], np.cumsum(steps)])
    points, stations = resample_polyline(path, spacing)
    speed_hints = np.interp(stations, distance[keep], speeds[keep])

    timed = [
        TimedPose(int(time), tuple(float(v) for v in position), tuple(float(v) for v in matrix_to_quaternion(rotation)))
        for time, position, rotation in zip(trajectory.times_ns, positions, trajectory.rotations)]
    route = Route(name=RECORDED_DRIVE, anchor=trajectory.anchor, points=points, speed_hints_mps=speed_hints, timed=timed)
    return route, [Spawn(name=START_SPAWN, on_route=RECORDED_DRIVE, at_m=0.0)]
