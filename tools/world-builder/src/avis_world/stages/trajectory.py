"""Trajectory (04b §4). Milestone 1 uses the provided poses; the compute path is milestone 3's (task 23).

Reconstruction works in one **working frame** per recording: the anchor frame (04a §3.4) of the
level-16 cell where the first pose lies. Every pose is carried from the pack's geo frame into it
through ECEF in ``f64``; later stages re-express what they make in each tile's or track's own anchor
frame. ``pose_at`` interpolates like the World does (04 §4.5): position linearly, rotation by slerp.
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from avis_world.geo import (
    ANCHOR_LEVEL, CellId, RigidTransform, anchor_frame, matrix_to_quaternion, quaternion_to_matrix, slerp, to_geodetic,
)
from avis_world.recording import PoseRecords, Recording
from avis_world.stages.base import BuildContext, Mode, Stage

MAX_GAP_NS = 500_000_000  # gaps over 0.5 s give a warning, and nothing is interpolated across them (04 §4.5)
END_TOLERANCE_NS = 50_000_000  # just before the first or after the last pose, the nearest pose is held


@dataclass
class Trajectory:
    """The vehicle's poses (vehicle → working frame) with their quality, in timestamp order."""

    anchor: CellId  # the working frame is this cell's anchor frame
    geo_to_working: RigidTransform  # the pack's geo frame → the working frame
    times_ns: np.ndarray  # n i64, strictly increasing
    rotations: np.ndarray  # n × 3 × 3
    positions: np.ndarray  # n × 3
    quality: np.ndarray  # n u8
    sigma: np.ndarray  # n × 6 f32
    gaps: list[tuple[int, int]]  # (from, to) of every gap over MAX_GAP_NS

    def __post_init__(self):
        self._quaternions = np.array([matrix_to_quaternion(rotation) for rotation in self.rotations]).reshape(-1, 4)

    def __len__(self) -> int:
        return len(self.times_ns)

    def pose(self, index: int) -> RigidTransform:
        return RigidTransform(self.rotations[index].copy(), self.positions[index].copy())

    def pose_at(self, time_ns: int) -> RigidTransform | None:
        """The vehicle → working frame pose at ``time_ns``; None outside the poses or inside a gap."""
        times = self.times_ns
        if len(times) == 0:
            return None
        if time_ns <= times[0]:
            return self.pose(0) if times[0] - time_ns <= END_TOLERANCE_NS else None
        if time_ns >= times[-1]:
            return self.pose(len(times) - 1) if time_ns - times[-1] <= END_TOLERANCE_NS else None
        after = int(np.searchsorted(times, time_ns, side="right"))
        before = after - 1
        if times[before] == time_ns:
            return self.pose(before)
        span = int(times[after] - times[before])
        if span > MAX_GAP_NS:
            return None
        fraction = (time_ns - int(times[before])) / span
        position = self.positions[before] + fraction * (self.positions[after] - self.positions[before])
        rotation = quaternion_to_matrix(slerp(self._quaternions[before], self._quaternions[after], fraction))
        return RigidTransform(rotation, position)

    def driven_distance(self) -> float:
        return float(np.linalg.norm(np.diff(self.positions, axis=0), axis=1).sum()) if len(self) > 1 else 0.0


def working_frame(recording: Recording, first_position_in_geo_frame) -> tuple[CellId, RigidTransform]:
    """The working anchor (the level-16 cell of the first pose) and the geo frame → working frame transform."""
    geo_to_ecef = recording.geo_frame_to_ecef()
    anchor = CellId.containing(to_geodetic(geo_to_ecef.apply(first_position_in_geo_frame)), ANCHOR_LEVEL)
    return anchor, anchor_frame(anchor).inverse() @ geo_to_ecef


def make_trajectory(recording: Recording, poses: PoseRecords) -> Trajectory:
    if len(poses.times_ns) == 0:
        raise ValueError(f"{recording.directory}: the pose stream is empty")
    if np.any(np.diff(poses.times_ns) <= 0):
        raise ValueError(f"{recording.directory}: pose timestamps don't strictly increase")
    anchor, geo_to_working = working_frame(recording, poses.positions[0])
    rotations = np.einsum("ij,njk->nik", geo_to_working.rotation, poses.rotations)
    # Re-orthonormalise: the pack stores f64 matrices, which may be off by rounding
    rotations = np.array([quaternion_to_matrix(matrix_to_quaternion(rotation)) for rotation in rotations]).reshape(-1, 3, 3)
    steps = np.diff(poses.times_ns)
    gaps = [(int(poses.times_ns[i]), int(poses.times_ns[i + 1])) for i in np.flatnonzero(steps > MAX_GAP_NS)]
    return Trajectory(
        anchor=anchor, geo_to_working=geo_to_working, times_ns=poses.times_ns.copy(), rotations=rotations,
        positions=geo_to_working.apply(poses.positions), quality=poses.quality.copy(), sigma=poses.sigma.copy(), gaps=gaps)


class TrajectoryProvided(Stage):
    """The pack's pose stream as it is, with its quality; also writes the ``recorded_drive`` route and its spawn."""

    stage = "trajectory"
    mode = Mode.provided
    method = "the pack's pose stream as it is, with its quality"

    def run(self, context: BuildContext) -> None:
        from avis_world.routes import ROUTE_SPACING_M, make_recorded_drive

        trajectory = make_trajectory(context.recording, context.recording.read_poses())
        for start, end in trajectory.gaps:
            context.warn(self.stage, f"no pose for {(end - start) / 1e9:.2f} s from {start} ns (gaps over 0.5 s aren't interpolated)")
        context.results[self.stage] = trajectory
        route, spawns = make_recorded_drive(trajectory)
        context.results["routes"] = [route] if route else []
        context.results["spawns"] = spawns
        if route is None:
            context.warn(self.stage, "the vehicle didn't move: no recorded_drive route")
        context.settings[self.stage] = {
            "working_anchor": str(trajectory.anchor), "poses": len(trajectory), "max_gap_s": MAX_GAP_NS / 1e9,
            "route_spacing_m": ROUTE_SPACING_M}
