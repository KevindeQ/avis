"""
The box file (.avb) of a sequence pack: the provided 3D boxes (docs/design/04-scenario-and-dataset.md §4.3; keep the two
in step). All values are little-endian and nothing is aligned. Coordinates are in the source frame, like the poses.

File header (24 bytes):
    4 bytes   Signature "AVBX"
    u32       Format version (1)
    u32       Number of objects
    u32       Number of frames in the dynamic index
    u64       Number of dynamic instances

Object table (one record of 256 bytes per object, in object id order):
    u32       object_id: stable per sequence; the conversion uses it as the actor's track id
    u8        class: the Avis class id (data/world/class_table.yaml)
    u8        dynamic: 1 when the object moves; its poses are the dynamic instances with its id
    u16       semantic_id: the source's label
    u32       instance_id: the source's instance id
    f64x3     center
    f32x3     extent: the full size along the box's own x, y and z axes
    f32x4     rotation: unit quaternion (w, x, y, z), box → source frame, w ≥ 0
    f64x3 × 8 corners: corner i = center + R · (±extent / 2), with + on x when bit 0 of i is set, on y for bit 1, on z
              for bit 2

    A dynamic object's center, extent, rotation and corners are those of its first instance.

Dynamic index (16 bytes per frame, timestamps strictly increasing):
    i64       timestamp_ns
    u32       first_instance
    u32       count

Dynamic instances (56 bytes each, grouped by frame, in object id order within a frame):
    u32       object_id
    f64x3     center
    f32x3     extent
    f32x4     rotation (w, x, y, z)
"""

from collections.abc import Sequence
from dataclasses import dataclass, field
from pathlib import Path
import struct

import numpy as np

from data_trace.exceptions import ConfigurationError, PackFormatError
from data_trace.formats.format_pack import validate_timestamps

BOX_SIGNATURE = b"AVBX"
BOX_VERSION = 1
BOX_HEADER = struct.Struct("<4sIIIQ")
OBJECT_RECORD = struct.Struct("<IBBHI3d3f4f24d")
FRAME_RECORD = struct.Struct("<qII")
INSTANCE_RECORD = struct.Struct("<I3d3f4f")


@dataclass(frozen=True)
class BoxPose:
    center: tuple[float, float, float]
    extent: tuple[float, float, float]
    rotation: tuple[float, float, float, float]  # w, x, y, z

    def corners(self) -> np.ndarray:
        """
        The 8 corners in the file's order (corner i has +x for bit 0, +y for bit 1, +z for bit 2)
        """
        w, x, y, z = self.rotation
        rotation = np.array([
            [1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)],
        ])
        half = np.asarray(self.extent, dtype=np.float64) / 2
        signs = np.array([[1 if index & bit else -1 for bit in (1, 2, 4)] for index in range(8)], dtype=np.float64)
        return np.asarray(self.center, dtype=np.float64) + (signs * half) @ rotation.T


@dataclass(frozen=True)
class BoxObject:
    object_id: int
    class_id: int
    semantic_id: int
    instance_id: int
    pose: BoxPose
    dynamic: bool = False


@dataclass(frozen=True)
class BoxInstance:
    object_id: int
    pose: BoxPose


@dataclass(frozen=True)
class BoxFrame:
    timestamp_ns: int
    instances: tuple[BoxInstance, ...] = ()


@dataclass
class BoxFile:
    objects: list[BoxObject] = field(default_factory=list)
    frames: list[BoxFrame] = field(default_factory=list)

    @property
    def instance_count(self) -> int:
        return sum(len(frame.instances) for frame in self.frames)


def _normalised_rotation(rotation: Sequence[float]) -> tuple[float, float, float, float]:
    quaternion = np.asarray(rotation, dtype=np.float64)
    norm = np.linalg.norm(quaternion)
    if not np.isfinite(norm) or abs(norm - 1.0) > 1e-6:
        raise ConfigurationError(f"A box rotation must be a unit quaternion, not {tuple(rotation)}")
    if quaternion[0] < 0:
        quaternion = -quaternion
    return tuple(float(value) for value in quaternion)


def write_box_file(path: Path, boxes: BoxFile):
    objects = sorted(boxes.objects, key=lambda box: box.object_id)
    ids = [box.object_id for box in objects]
    if len(set(ids)) != len(ids):
        raise ConfigurationError("Box object ids must be unique")
    dynamic_ids = {box.object_id for box in objects if box.dynamic}
    validate_timestamps(stream_name="boxes", timestamps=[frame.timestamp_ns for frame in boxes.frames])
    for frame in boxes.frames:
        frame_ids = [instance.object_id for instance in frame.instances]
        if len(set(frame_ids)) != len(frame_ids):
            raise ConfigurationError(f"Frame {frame.timestamp_ns} has an object twice")
        unknown = set(frame_ids) - dynamic_ids
        if unknown:
            raise ConfigurationError(f"Frame {frame.timestamp_ns} has instances of objects that aren't dynamic objects: {sorted(unknown)}")

    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as file:
        file.write(BOX_HEADER.pack(BOX_SIGNATURE, BOX_VERSION, len(objects), len(boxes.frames), boxes.instance_count))

        for box in objects:
            rotation = _normalised_rotation(box.pose.rotation)
            pose = BoxPose(center=box.pose.center, extent=box.pose.extent, rotation=rotation)
            file.write(OBJECT_RECORD.pack(
                box.object_id, box.class_id, int(box.dynamic), box.semantic_id, box.instance_id,
                *pose.center, *pose.extent, *rotation, *pose.corners().reshape(-1)))

        first_instance = 0
        for frame in boxes.frames:
            file.write(FRAME_RECORD.pack(frame.timestamp_ns, first_instance, len(frame.instances)))
            first_instance += len(frame.instances)

        for frame in boxes.frames:
            for instance in sorted(frame.instances, key=lambda instance: instance.object_id):
                file.write(INSTANCE_RECORD.pack(
                    instance.object_id, *instance.pose.center, *instance.pose.extent,
                    *_normalised_rotation(instance.pose.rotation)))


def read_box_file(path: Path) -> BoxFile:
    data = path.read_bytes()
    if len(data) < BOX_HEADER.size:
        raise PackFormatError(f"\"{path.name}\" is too short for a box file")
    signature, version, object_count, frame_count, instance_count = BOX_HEADER.unpack_from(data, 0)
    if signature != BOX_SIGNATURE:
        raise PackFormatError(f"\"{path.name}\" isn't a box file")
    if version != BOX_VERSION:
        raise PackFormatError(f"\"{path.name}\" has box format version {version}; only version {BOX_VERSION} is read")
    expected = (BOX_HEADER.size + object_count * OBJECT_RECORD.size + frame_count * FRAME_RECORD.size
                + instance_count * INSTANCE_RECORD.size)
    if len(data) != expected:
        raise PackFormatError(f"\"{path.name}\" is {len(data)} bytes, not the {expected} its header implies")

    offset = BOX_HEADER.size
    objects = []
    for _ in range(object_count):
        values = OBJECT_RECORD.unpack_from(data, offset)
        offset += OBJECT_RECORD.size
        object_id, class_id, dynamic, semantic_id, instance_id = values[:5]
        objects.append(BoxObject(
            object_id=object_id, class_id=class_id, semantic_id=semantic_id, instance_id=instance_id,
            pose=BoxPose(center=values[5:8], extent=values[8:11], rotation=values[11:15]), dynamic=bool(dynamic)))

    index = []
    for _ in range(frame_count):
        index.append(FRAME_RECORD.unpack_from(data, offset))
        offset += FRAME_RECORD.size

    instances = []
    for _ in range(instance_count):
        values = INSTANCE_RECORD.unpack_from(data, offset)
        offset += INSTANCE_RECORD.size
        instances.append(BoxInstance(
            object_id=values[0], pose=BoxPose(center=values[1:4], extent=values[4:7], rotation=values[7:11])))

    frames = []
    for timestamp_ns, first_instance, count in index:
        if first_instance + count > instance_count:
            raise PackFormatError(f"\"{path.name}\" has a frame whose instances run past the end")
        frames.append(BoxFrame(timestamp_ns=timestamp_ns, instances=tuple(instances[first_instance:first_instance + count])))

    return BoxFile(objects=objects, frames=frames)
