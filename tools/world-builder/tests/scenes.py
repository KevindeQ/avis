"""Small sequence packs with data, written by data-trace's writer, for the stages that read streams (task 18.5).

A scene is a lidar on a vehicle near Karlsruhe (the pack's geo frame is local ENU at 49°N 8.4°E, 115 m):
poses, sweeps given in the geo frame (converted to the sensor frame here), boxes, and fused points.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

from data_trace.canonical.manifest import Product, SequenceMetadata
from data_trace.canonical.rig import Extrinsics, Rig, Sensor
from data_trace.canonical.sequence_pack import SequencePackWriter
from data_trace.formats.format_boxes import BoxFile, BoxFrame, BoxInstance, BoxObject, BoxPose
from data_trace.formats.format_pack import LidarSweep
from data_trace.formats.format_point_tiles import TILE_SIZE_M, PointTile
from data_trace.types.type_pose import PoseTypeDeclaration, SIGMA_FIELDS, TRANSFORM_FIELDS

T0 = 1_600_000_000_000_000_000
PERIOD_NS = 100_000_000
SWEEP_OFFSET_NS = 3_000_000
LIDAR_HEIGHT = 1.8
ORIGIN = {"latitude_deg": 49.0, "longitude_deg": 8.4, "height_m": 115.0}
CAR = 40  # Avis class ids (data/world/class_table.yaml)
POLE = 20
ROAD = 1
CAR_EXTENT = (4.5, 1.9, 1.6)


def yaw_quaternion(yaw: float) -> tuple[float, float, float, float]:
    return (float(np.cos(yaw / 2)), 0.0, 0.0, float(np.sin(yaw / 2)))


def frame_time(frame: int) -> int:
    return T0 + frame * PERIOD_NS


def sweep_time(frame: int) -> int:
    return frame_time(frame) + SWEEP_OFFSET_NS


@dataclass
class Scene:
    frames: int = 10
    positions: list[tuple[float, float, float]] | None = None  # vehicle per frame (geo frame); default at the origin
    yaws: list[float] | None = None
    pose_frames: list[int] | None = None  # the frames with a pose; default every frame
    sweeps: dict[int, np.ndarray] = field(default_factory=dict)  # frame → returns in the geo frame
    objects: list[BoxObject] = field(default_factory=list)
    tracks: dict[int, dict[int, BoxPose]] = field(default_factory=dict)  # object id → frame → pose
    fused: tuple | None = None  # positions (geo frame), class ids, and optionally normals (default up)

    def vehicle(self, frame: int) -> tuple[np.ndarray, float]:
        position = np.asarray(self.positions[frame] if self.positions else (0.0, 0.0, 0.0), dtype=np.float64)
        return position, (self.yaws[frame] if self.yaws else 0.0)


def write_scene(directory: Path, scene: Scene) -> Path:
    writer = SequencePackWriter(directory=directory)
    pose_frames = scene.pose_frames if scene.pose_frames is not None else list(range(scene.frames))
    writer.write_frames(timestamps=[frame_time(f) for f in range(scene.frames)],
                        has_pose=[f in pose_frames for f in range(scene.frames)], rate_hz=10.0)
    records = []
    for frame in pose_frames:
        position, yaw = scene.vehicle(frame)
        c, s = np.cos(yaw), np.sin(yaw)
        transform = [c, -s, 0.0, position[0], s, c, 0.0, position[1], 0.0, 0.0, 1.0, position[2]]
        record = {"timestamp_ns": frame_time(frame), "quality": 1}
        record.update(zip(TRANSFORM_FIELDS, (float(v) for v in transform)))
        record.update(zip(SIGMA_FIELDS, [0.0] * 6))
        records.append(record)
    writer.write_stream(name="poses", type_declaration=PoseTypeDeclaration(), records=records, rate_hz=10.0)

    sweeps = []
    for frame in sorted(scene.sweeps):
        position, yaw = scene.vehicle(frame)
        c, s = np.cos(yaw), np.sin(yaw)
        rotation = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]])
        sensor = position + np.array([0.0, 0.0, LIDAR_HEIGHT])
        local = (np.asarray(scene.sweeps[frame], dtype=np.float64) - sensor) @ rotation
        sweeps.append((sweep_time(frame), LidarSweep(positions=local.astype(np.float32),
                                                     intensity=np.full(len(local), 0.5, dtype=np.float32))))
    writer.write_lidar_stream(name="velodyne", sweeps=sweeps, rate_hz=10.0)

    products = {"poses": Product(source="scene")}
    if scene.objects:
        frames = [BoxFrame(frame_time(frame), tuple(
            BoxInstance(object_id, poses[frame]) for object_id, poses in sorted(scene.tracks.items()) if frame in poses))
            for frame in range(scene.frames)]
        writer.write_boxes(BoxFile(objects=list(scene.objects), frames=frames))
        products["boxes"] = Product(source="scene")
    if scene.fused is not None:
        positions, classes = scene.fused[:2]
        all_normals = scene.fused[2] if len(scene.fused) > 2 else np.tile([0.0, 0.0, 1.0], (len(positions), 1))
        cells = np.floor(positions[:, :2] / TILE_SIZE_M).astype(int)
        tiles = []
        for tile_x, tile_y in sorted({tuple(cell) for cell in cells}, key=lambda cell: (cell[1], cell[0])):
            members = np.flatnonzero((cells[:, 0] == tile_x) & (cells[:, 1] == tile_y))
            normals = all_normals[members]
            tiles.append(PointTile(tile_x=tile_x, tile_y=tile_y, positions=positions[members],
                                   colours=np.full((len(members), 3), 100, dtype=np.uint8),
                                   labels=classes[members].astype(np.uint8), normals=normals))
        writer.write_point_tiles(tiles)
        products["fused_points"] = Product(source="scene")
        products["labels"] = Product(source="scene")

    writer.write_rig(Rig(vehicle={"origin": "rear-axle centre on the ground"}, sensors=[
        Sensor(id="velodyne", kind="lidar", stream="velodyne", model="generic",
               extrinsics=Extrinsics((0.0, 0.0, LIDAR_HEIGHT), (1.0, 0.0, 0.0, 0.0)), time_source="sensor",
               properties={"beams": 64, "rate_hz": 10.0, "intensity_model": "reflectance"})]))
    writer.finish(SequenceMetadata(
        dataset="synthetic", sequence=directory.name, source_version="1", adapter_name="synthetic", adapter_version="0.1.0",
        epoch=2020.7, geo_frame={"kind": "local_enu", "origin": dict(ORIGIN)}, split="train", products=products))
    return directory


def box(object_id: int, center, class_id: int = CAR, extent=CAR_EXTENT, yaw: float = 0.0, dynamic: bool = False) -> BoxObject:
    return BoxObject(object_id=object_id, class_id=class_id, semantic_id=0, instance_id=object_id,
                     pose=BoxPose(center=tuple(float(v) for v in center), extent=extent, rotation=yaw_quaternion(yaw)),
                     dynamic=dynamic)


def pose(center, extent=CAR_EXTENT, yaw: float = 0.0) -> BoxPose:
    return BoxPose(center=tuple(float(v) for v in center), extent=extent, rotation=yaw_quaternion(yaw))
