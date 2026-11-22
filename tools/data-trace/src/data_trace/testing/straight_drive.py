"""
The tiny synthetic sequence pack: a straight drive of 20 frames eastwards at 10 m/s near Karlsruhe, in a local ENU source
frame. It has every kind of file a sequence pack holds today: the reference timeline, provided poses (with a gap at
frame 7), INS at 100 Hz, a rig, one camera of 8 × 8 PNGs with exposure and gain, one lidar with all channels and two boxes (a
parked car and a car driving ahead). The C++ readers' tests (task 16.8) read the copy in tests/data/dataset/.

Every value is exact in its stored type or computed without transcendental functions, so the bytes are the same on
every machine.
"""

from pathlib import Path

import numpy as np

from data_trace.canonical.manifest import Product, SequenceMetadata
from data_trace.canonical.rig import Extrinsics, Rig, Sensor
from data_trace.canonical.sequence_pack import CameraImage, SequencePackWriter
from data_trace.formats.format_boxes import BoxFile, BoxFrame, BoxInstance, BoxObject, BoxPose
from data_trace.formats.format_pack import LidarSweep
from data_trace.pack.timestamps import TIMESTAMP_PROPERTY
from data_trace.testing.png import encode_png_rgb
from data_trace.types.type_ins import INS_DOUBLE_FIELDS, INS_INTEGER_FIELDS
from data_trace.types.type_pose import PoseTypeDeclaration, SIGMA_FIELDS, TRANSFORM_FIELDS
from data_trace.types.type_ins import InsTypeDeclaration

SEQUENCE = "straight_drive"
FRAME_COUNT = 20
FRAME_PERIOD_NS = 100_000_000
# 2020-09-13 12:26:40 UTC
TIME_BASE_NS = 1_600_000_000_000_000_000
EPOCH = 2020.7
SPEED_M_S = 10.0
FRAME_WITHOUT_POSE = 7
ORIGIN = {"latitude_deg": 49.0, "longitude_deg": 8.4, "height_m": 115.0}
# Degrees of longitude per metre east at 49°N, as a literal so no cosine is involved
LONGITUDE_DEG_PER_M = 1.3692e-5

INS_PERIOD_NS = 10_000_000
INS_OFFSET_NS = 2_000_000
INS_COUNT = 191
LIDAR_OFFSET_NS = 3_000_000
LIDAR_RINGS = 4
LIDAR_COLUMNS = 16
IMAGE_SIZE = 8

CAR_CLASS = 40
KITTI360_CAR_LABEL = 26
SQRT_HALF = 0.7071067811865476


def frame_timestamp(frame: int) -> int:
    return TIME_BASE_NS + frame * FRAME_PERIOD_NS


def vehicle_x(frame: int) -> float:
    return frame * SPEED_M_S * FRAME_PERIOD_NS / 1e9


def pose_records() -> list[dict]:
    records = []
    for frame in range(FRAME_COUNT):
        if frame == FRAME_WITHOUT_POSE:
            continue
        transform = [1.0, 0.0, 0.0, vehicle_x(frame),
                     0.0, 1.0, 0.0, 0.0,
                     0.0, 0.0, 1.0, 0.0]
        record = {TIMESTAMP_PROPERTY: frame_timestamp(frame), "quality": 1}
        record.update(zip(TRANSFORM_FIELDS, transform))
        record.update(zip(SIGMA_FIELDS, [0.02, 0.02, 0.05, 0.001, 0.001, 0.002]))
        records.append(record)
    return records


def ins_records() -> list[dict]:
    records = []
    for index in range(INS_COUNT):
        x = SPEED_M_S * index * INS_PERIOD_NS / 1e9
        values = dict.fromkeys(INS_DOUBLE_FIELDS, 0.0)
        values.update(
            lat=ORIGIN["latitude_deg"], lon=ORIGIN["longitude_deg"] + x * LONGITUDE_DEG_PER_M, alt=ORIGIN["height_m"],
            velocity_east=SPEED_M_S, velocity_forward=SPEED_M_S, acceleration_z=9.80665, acceleration_up=9.80665,
            accuracy_position=0.02, accuracy_velocity=0.01)
        values.update(zip(INS_INTEGER_FIELDS, [4, 10, 4, 4, 4]))
        values[TIMESTAMP_PROPERTY] = TIME_BASE_NS + INS_OFFSET_NS + index * INS_PERIOD_NS
        records.append(values)
    return records


def camera_images() -> list[CameraImage]:
    images = []
    for frame in range(FRAME_COUNT):
        pixels = bytes(
            value
            for row in range(IMAGE_SIZE) for column in range(IMAGE_SIZE)
            for value in (row * 32, column * 32, frame * 12))
        images.append(CameraImage(
            timestamp_ns=frame_timestamp(frame), data=encode_png_rgb(IMAGE_SIZE, IMAGE_SIZE, pixels),
            exposure_us=2000.0 + frame, gain=1.0))
    return images


def lidar_sweeps() -> list[tuple[int, LidarSweep]]:
    # A wall 25 m east of the start, seen in the sensor frame as the vehicle approaches it; ring r, column k
    sweeps = []
    rings, columns = np.meshgrid(np.arange(LIDAR_RINGS), np.arange(LIDAR_COLUMNS), indexing="ij")
    rings, columns = rings.reshape(-1), columns.reshape(-1)
    for frame in range(FRAME_COUNT):
        positions = np.stack([
            np.full(rings.shape, 25.0 - vehicle_x(frame)),
            -4.0 + 0.5 * columns,
            -1.0 + 0.5 * rings,
        ], axis=1).astype(np.float32)
        sweeps.append((frame_timestamp(frame) + LIDAR_OFFSET_NS, LidarSweep(
            positions=positions,
            intensity=((columns + 1) / 16.0).astype(np.float32),
            ring=rings.astype(np.uint8),
            time_offset=(columns * 6_250_000).astype(np.int32))))
    return sweeps


def boxes() -> BoxFile:
    car_extent = (4.5, 1.9, 1.6)
    parked = BoxObject(
        object_id=1, class_id=CAR_CLASS, semantic_id=KITTI360_CAR_LABEL, instance_id=26001,
        pose=BoxPose(center=(12.0, 3.5, 0.8), extent=car_extent, rotation=(SQRT_HALF, 0.0, 0.0, SQRT_HALF)))

    def ahead(frame: int) -> BoxPose:
        return BoxPose(center=(8.0 + vehicle_x(frame), 0.0, 0.8), extent=car_extent, rotation=(1.0, 0.0, 0.0, 0.0))

    driving = BoxObject(
        object_id=2, class_id=CAR_CLASS, semantic_id=KITTI360_CAR_LABEL, instance_id=26002, pose=ahead(0), dynamic=True)
    frames = [
        BoxFrame(timestamp_ns=frame_timestamp(frame), instances=(BoxInstance(object_id=2, pose=ahead(frame)),))
        for frame in range(FRAME_COUNT)]
    return BoxFile(objects=[parked, driving], frames=frames)


def metadata() -> SequenceMetadata:
    return SequenceMetadata(
        dataset="synthetic", sequence=SEQUENCE, source_version="1", adapter_name="synthetic", adapter_version="0.1.0",
        epoch=EPOCH, geo_frame={"kind": "local_enu", "origin": dict(ORIGIN)}, split="train",
        products={
            "poses": Product(source="synthetic", caveats=["a straight line at constant speed"]),
            "boxes": Product(source="synthetic")})


def rig() -> Rig:
    # A camera 1.5 m forward at 1.4 m, a lidar above the rear axle at 1.8 m, the INS at 0.9 m
    return Rig(vehicle={"origin": "rear-axle centre on the ground"}, sensors=[
        Sensor(id="ins", kind="ins", stream="ins", extrinsics=Extrinsics((0.0, 0.0, 0.9), (1.0, 0.0, 0.0, 0.0)),
               time_source="sensor", properties={"rate_hz": 100.0}),
        Sensor(id="velodyne", kind="lidar", stream="velodyne", model="generic",
               extrinsics=Extrinsics((0.0, 0.0, 1.8), (1.0, 0.0, 0.0, 0.0)), time_source="sensor",
               properties={"beams": LIDAR_RINGS, "rate_hz": 10.0}),
        Sensor(id="image_00", kind="camera", stream="image_00", model="pinhole",
               intrinsics={"width": IMAGE_SIZE, "height": IMAGE_SIZE, "fx": 8.0, "fy": 8.0, "cx": 4.0, "cy": 4.0,
                           "k1": 0.0, "k2": 0.0, "p1": 0.0, "p2": 0.0, "k3": 0.0},
               extrinsics=Extrinsics((1.5, 0.0, 1.4), (1.0, 0.0, 0.0, 0.0)), time_source="sensor", latency_s=0.001),
    ])


def write_straight_drive(root: Path) -> SequencePackWriter:
    """
    Writes the pack into root/straight_drive and returns the writer (its results say what was written)
    """
    writer = SequencePackWriter(directory=root / SEQUENCE)
    writer.write_frames(
        timestamps=[frame_timestamp(frame) for frame in range(FRAME_COUNT)],
        has_pose=[frame != FRAME_WITHOUT_POSE for frame in range(FRAME_COUNT)], rate_hz=10.0)
    writer.write_stream(name="poses", type_declaration=PoseTypeDeclaration(), records=pose_records(), rate_hz=10.0)
    writer.write_stream(name="ins", type_declaration=InsTypeDeclaration(), records=ins_records(), rate_hz=100.0)
    writer.write_camera_stream(name="image_00", images=camera_images(), rate_hz=10.0)
    writer.write_lidar_stream(name="velodyne", sweeps=lidar_sweeps(), rate_hz=10.0)
    writer.write_boxes(boxes())
    writer.write_rig(rig())
    writer.finish(metadata())
    return writer
