"""Removal of what moves and what could move, and the actors it leaves (04b §5).

``DynamicRemoval`` reads the selected lidars' sweeps, places them with the trajectory and the rig (the
deskew stage decides the point times; milestone 1 takes sweeps as instantaneous) and marks what's
removed in them and in the provided fused points: in a movable box (``boxes``), transient
(``free_space``), or both. Its result, a ``Removal``, is what the surface (task 18.6) reads.
"""

from __future__ import annotations

from dataclasses import asdict, dataclass, field

import numpy as np

from avis_world.actors import STATIONARY_TRAVEL_M, actors_from_boxes
from avis_world.class_table import load_class_table
from avis_world.recording import FusedPoints
from avis_world.removal import (
    CARVED, IN_BOX, TIMELESS, BoxSettings, BoxTimeline, CarvingSettings, SweepRays, carve, movable_class_ids, points_in_boxes,
)
from avis_world.stages.base import BuildContext, Mode, Stage


@dataclass
class SweepPoints:
    """One sweep placed in the working frame, and what's removed from it (``KEPT``, or ``IN_BOX`` | ``CARVED``)."""

    sensor: str
    time_ns: int
    origin: np.ndarray  # the sensor's position
    points: np.ndarray  # m × 3, working frame
    removed: np.ndarray  # m u8
    intensity: np.ndarray | None = None  # m f32, as recorded
    ring: np.ndarray | None = None  # m u8


@dataclass
class Removal:
    sweeps: list[SweepPoints] = field(default_factory=list)
    fused: FusedPoints | None = None  # in the working frame
    fused_removed: np.ndarray | None = None  # u8 reasons
    skipped_sweeps: int = 0  # sweeps without a pose at their time

    def statistics(self) -> dict:
        def counts(reasons) -> dict:
            return {"points": int(len(reasons)), "in_box": int(np.count_nonzero(reasons & IN_BOX)),
                    "carved": int(np.count_nonzero(reasons & CARVED))}
        statistics = {"sweeps": len(self.sweeps), "skipped_sweeps": self.skipped_sweeps}
        if self.sweeps:
            statistics["sweep_points"] = counts(np.concatenate([sweep.removed for sweep in self.sweeps]))
        if self.fused_removed is not None:
            statistics["fused_points"] = counts(self.fused_removed)
        return statistics


def ground_classes(classes: np.ndarray) -> np.ndarray:
    """Which labelled points are of a ground class: free-space carving keeps them (04b §5)."""
    ground = np.zeros(256, dtype=bool)
    for info in load_class_table().classes:
        ground[info.id] = info.ground
    return ground[np.asarray(classes, dtype=np.uint8)]


def lidar_ids(inputs) -> list[str]:
    """The sensors among a stage's inputs: channels named by a sensor id alone."""
    return [item.name for item in inputs if item.kind == "channel" and "." not in item.name]


def place_sweeps(context: BuildContext, sensors: list[str]) -> tuple[list[SweepPoints], int]:
    trajectory = context.results["trajectory"]
    recording = context.recording
    placed, skipped = [], 0
    for sensor_id in sensors:
        sensor = recording.sensors[sensor_id]
        for time_ns, sweep in recording.read_sweeps(sensor):
            pose = trajectory.pose_at(time_ns)
            if pose is None:
                skipped += 1
                continue
            sensor_to_working = pose @ sensor.extrinsics
            points = sensor_to_working.apply(np.asarray(sweep.positions, dtype=np.float64))
            placed.append(SweepPoints(sensor_id, int(time_ns), sensor_to_working.translation.copy(), points,
                                      np.zeros(len(points), dtype=np.uint8), sweep.intensity, sweep.ring))
    placed.sort(key=lambda sweep: (sweep.time_ns, sweep.sensor))
    return placed, skipped


class DynamicRemoval(Stage):
    """Removes points inside provided movable boxes and points that free-space carving finds transient (D-268).

    ``parameters``: ``methods`` (the ones the plan kept: ``boxes``, ``free_space``), ``movable_classes``.
    """

    stage = "dynamic_removal"
    mode = Mode.provided
    method = "points in the provided boxes"

    def __init__(self, inputs, parameters=None, box_settings: BoxSettings = BoxSettings(),
                 carving_settings: CarvingSettings = CarvingSettings()):
        super().__init__(inputs, parameters)
        self.box_settings = box_settings
        self.carving_settings = carving_settings

    def run(self, context: BuildContext) -> None:
        methods = self.parameters.get("methods", [])
        trajectory = context.results["trajectory"]
        recording = context.recording
        movable = movable_class_ids(self.parameters.get("movable_classes", "default"), load_class_table())

        removal = Removal()
        removal.sweeps, removal.skipped_sweeps = place_sweeps(context, lidar_ids(self.inputs))
        if removal.skipped_sweeps:
            context.warn(self.stage, f"{removal.skipped_sweeps} sweeps have no pose at their time and aren't used")
        fused = recording.read_fused_points()
        if fused is not None:
            fused = FusedPoints(trajectory.geo_to_working.apply(fused.positions), fused.colours, fused.classes,
                                fused.normals @ trajectory.geo_to_working.rotation.T)
            removal.fused, removal.fused_removed = fused, np.zeros(len(fused.positions), dtype=np.uint8)

        if "boxes" in methods:
            timeline = BoxTimeline(recording.read_boxes(), movable, trajectory.geo_to_working)
            for sweep in removal.sweeps:
                sweep.removed[points_in_boxes(sweep.points, timeline.at(sweep.time_ns), self.box_settings)] |= IN_BOX
            if fused is not None:
                removal.fused_removed[points_in_boxes(fused.positions, timeline.every_box(), self.box_settings)] |= IN_BOX

        if "free_space" in methods and removal.sweeps:
            rays = [SweepRays(sweep.time_ns, sweep.origin, sweep.points) for sweep in removal.sweeps]
            parts = [sweep.points for sweep in removal.sweeps]
            times = [np.full(len(sweep.points), sweep.time_ns, dtype=np.int64) for sweep in removal.sweeps]
            if fused is not None:
                parts.append(fused.positions)
                times.append(np.full(len(fused.positions), TIMELESS, dtype=np.int64))
            transient, _, _ = carve(np.concatenate(parts), np.concatenate(times), rays, self.carving_settings)
            start = 0
            for sweep in removal.sweeps:
                sweep.removed[transient[start:start + len(sweep.points)]] |= CARVED
                start += len(sweep.points)
            if fused is not None:
                removal.fused_removed[transient[start:] & ~ground_classes(fused.classes)] |= CARVED

        context.results[self.stage] = removal
        settings = {"methods": list(methods), "movable_classes": sorted(movable), "deskew": "instantaneous"}
        if "boxes" in methods:
            settings["boxes"] = asdict(self.box_settings)
        if "free_space" in methods:
            settings["free_space"] = {**self.carving_settings.as_dict(), "kept": "fused points of ground classes"}
        settings["statistics"] = removal.statistics()
        context.settings[self.stage] = settings


class DynamicRemovalComputed(DynamicRemoval):
    """Without boxes: only what free-space carving finds; parked objects stay (04b §5)."""

    mode = Mode.compute
    method = "free-space carving"


class ActorsFromBoxes(Stage):
    """Moving boxes become recorded actors with their tracks, parked ones stationary actors (04a §7)."""

    stage = "actors"
    mode = Mode.provided
    method = "recorded and stationary actors from the provided boxes"

    def run(self, context: BuildContext) -> None:
        trajectory = context.results["trajectory"]
        movable = movable_class_ids(self.parameters.get("movable_classes", "default"), load_class_table())
        actors = actors_from_boxes(context.recording.read_boxes(), movable, trajectory.geo_to_working, trajectory.anchor)
        context.results[self.stage] = actors
        context.settings[self.stage] = {
            "rule": "recorded when the box's centre gets at least stationary_travel_m from its first position",
            "stationary_travel_m": STATIONARY_TRAVEL_M, "recorded": len(actors.recorded), "stationary": len(actors.stationary)}
