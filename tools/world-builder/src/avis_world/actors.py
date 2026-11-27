"""Actors from the provided boxes (04b §5, 04a §7, appendix D).

- Only boxes of a **movable class** become actors (the removal's movable-class group).
- A box object becomes a **recorded actor** when it moved: its track's travel, the largest distance of
  any sample's centre from the first one, is at least ``STATIONARY_TRAVEL_M``. Otherwise it's a
  **stationary actor** with one pose: a static object's, or the sample nearest the track's mean centre.
- A recorded actor's samples are in the anchor frame of the level-16 cell where its track starts; a
  stationary actor's pose is in its own cell's anchor frame. Poses are the box's centre and orientation
  (box x forward, z up) → anchor frame, as unit quaternions ``(w, x, y, z)``.
- The **height offset** (the box's bottom above the ground below, flagged above 10 cm, D-225) needs the
  reconstructed ground, so ``measure_height_offsets`` runs after the surface (tasks 18.6, 18.7).
"""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass, field

import numpy as np

from avis_world.geo import ANCHOR_LEVEL, CellId, RigidTransform, anchor_frame, matrix_to_quaternion, quaternion_to_matrix, to_geodetic

STATIONARY_TRAVEL_M = 1.0  # a track that travels less than this is a parked object (recorded in the manifest)
HEIGHT_OFFSET_FLAG_M = 0.10  # D-225


@dataclass(frozen=True)
class TrackSample:
    time_ns: int
    position: np.ndarray  # 3 f64, anchor frame
    rotation: np.ndarray  # 4 f64 (w, x, y, z), box → anchor frame


@dataclass
class RecordedActor:
    track_id: int
    class_id: int
    extent: tuple[float, float, float]
    anchor: CellId
    samples: list[TrackSample]
    travel_m: float
    height_offset: float | None = None  # None until measured on the reconstructed ground
    height_offset_large: bool = False


@dataclass
class StationaryActor:
    track_id: int
    class_id: int
    extent: tuple[float, float, float]
    anchor: CellId
    position: np.ndarray
    rotation: np.ndarray
    source_drive: int = 0
    height_offset: float | None = None
    height_offset_large: bool = False


@dataclass
class Actors:
    recorded: list[RecordedActor] = field(default_factory=list)
    stationary: list[StationaryActor] = field(default_factory=list)


@dataclass(frozen=True)
class BoxState:
    """One box in the working frame."""

    center: np.ndarray
    rotation: np.ndarray  # 3 × 3, box → working frame
    extent: np.ndarray  # length, width, height


def box_state(pose, geo_to_working: RigidTransform) -> BoxState:
    rotation = geo_to_working.rotation @ quaternion_to_matrix(pose.rotation)
    return BoxState(center=geo_to_working.apply(np.asarray(pose.center, dtype=np.float64)), rotation=rotation,
                    extent=np.asarray(pose.extent, dtype=np.float64))


def object_tracks(boxes) -> dict[int, list[tuple[int, object]]]:
    """Each dynamic object's ``(timestamp_ns, BoxPose)`` samples, in time order."""
    tracks: dict[int, list] = {}
    for frame in boxes.frames:
        for instance in frame.instances:
            tracks.setdefault(instance.object_id, []).append((frame.timestamp_ns, instance.pose))
    return tracks


def anchor_of(position_in_working, working_anchor: CellId) -> tuple[CellId, RigidTransform]:
    """The level-16 cell of a working-frame point, and the working frame → that cell's anchor frame."""
    working_to_ecef = anchor_frame(working_anchor)
    cell = CellId.containing(to_geodetic(working_to_ecef.apply(position_in_working)), ANCHOR_LEVEL)
    return cell, anchor_frame(cell).inverse() @ working_to_ecef


def _pose_in(transform: RigidTransform, state: BoxState) -> tuple[np.ndarray, np.ndarray]:
    return transform.apply(state.center), matrix_to_quaternion(transform.rotation @ state.rotation)


def actors_from_boxes(boxes, movable: set[int], geo_to_working: RigidTransform, working_anchor: CellId,
                      stationary_travel_m: float = STATIONARY_TRAVEL_M) -> Actors:
    actors = Actors()
    tracks = object_tracks(boxes)
    for box in sorted(boxes.objects, key=lambda box: box.object_id):
        if box.class_id not in movable:
            continue
        extent = tuple(float(value) for value in box.pose.extent)
        samples = tracks.get(box.object_id, []) if box.dynamic else []
        if not samples:
            state = box_state(box.pose, geo_to_working)
            cell, transform = anchor_of(state.center, working_anchor)
            position, rotation = _pose_in(transform, state)
            actors.stationary.append(StationaryActor(box.object_id, box.class_id, extent, cell, position, rotation))
            continue
        states = [(time, box_state(pose, geo_to_working)) for time, pose in samples]
        centres = np.array([state.center for _, state in states])
        travel = float(np.linalg.norm(centres - centres[0], axis=1).max())
        if travel < stationary_travel_m:
            nearest = int(np.argmin(np.linalg.norm(centres - centres.mean(axis=0), axis=1)))
            cell, transform = anchor_of(centres[nearest], working_anchor)
            position, rotation = _pose_in(transform, states[nearest][1])
            actors.stationary.append(StationaryActor(box.object_id, box.class_id, extent, cell, position, rotation))
            continue
        cell, transform = anchor_of(centres[0], working_anchor)
        track = []
        for time, state in states:
            position, rotation = _pose_in(transform, state)
            track.append(TrackSample(int(time), position, rotation))
        actors.recorded.append(RecordedActor(box.object_id, box.class_id, extent, cell, track, travel))
    return actors


GroundHeight = Callable[[CellId, float, float], float | None]  # anchor, x, y in its frame → the ground's z there


def _bottom(position, rotation_wxyz, height: float) -> np.ndarray:
    return np.asarray(position) - quaternion_to_matrix(rotation_wxyz)[:, 2] * height / 2


def measure_height_offsets(actors: Actors, ground_height: GroundHeight) -> None:
    """Sets every actor's height offset: its box's bottom above the ground below (a recorded actor's median
    over its samples), and the flag when it's more than 10 cm either way (D-225). Without ground below, 0."""
    def offset(anchor: CellId, bottoms: list[np.ndarray]) -> float:
        values = [bottom[2] - ground for bottom in bottoms
                  if (ground := ground_height(anchor, float(bottom[0]), float(bottom[1]))) is not None]
        return float(np.median(values)) if values else 0.0

    for actor in actors.recorded:
        actor.height_offset = offset(actor.anchor, [_bottom(s.position, s.rotation, actor.extent[2]) for s in actor.samples])
        actor.height_offset_large = abs(actor.height_offset) > HEIGHT_OFFSET_FLAG_M
    for actor in actors.stationary:
        actor.height_offset = offset(actor.anchor, [_bottom(actor.position, actor.rotation, actor.extent[2])])
        actor.height_offset_large = abs(actor.height_offset) > HEIGHT_OFFSET_FLAG_M
