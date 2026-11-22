"""
The kitti360 adapter (04b §2.3, 04 §3, §4): reads one KITTI-360 sequence and writes it as a sequence pack, the canonical
recording. Everything leaves in Avis's frames: positions in the pack's local ENU frame at KITTI-360's Mercator origin
(shared by every sequence), bodies x forward, y left, z up. KITTI-360's Mercator frame and its pose frame never leave the
adapter.

What it writes:
- frames.avs: the image_00 timeline (04 §4.2a); without data_2d_raw, the frame-synchronised OXTS timestamps, which the
  manifest records as the timeline's source.
- poses.avs: the provided poses (data_poses/<sequence>/poses.txt), vehicle → pack frame, at their frames' timestamps.
- ins.avs: OXTS at 100 Hz (data_poses_oxts/<sequence>_extract) with its own timestamps.
- velodyne.avs/.avd, sick.avs/.avd, image_0N.avs/.avd: the sensors that are present.
- boxes.avb: static and dynamic boxes (data_3d_bboxes); pointcloud/: the fused static points (data_3d_semantics).
- rig.yaml from the calibration; manifest.yaml.

`products: none` declares nothing as provided: no poses, boxes or fused points, and every stream keeps its own
timestamps (which the adapter does anyway: no stream is resampled onto the frames).
"""

from collections.abc import Iterator
from dataclasses import dataclass, field
import logging
from pathlib import Path
import xml.etree.ElementTree as ElementTree

import numpy as np
import yaml

from data_trace.adapters.kitti360.calibration import FISHEYE_CAMERAS, PERSPECTIVE_CAMERAS, build_rig, pose_to_vehicle
from data_trace.adapters.kitti360.format_oxts import OxtsFormat
from data_trace.adapters.kitti360.labels import BY_ID, BY_KITTI_ID, LABELS
from data_trace.canonical.fused_points import FusedPointTiler
from data_trace.canonical.manifest import Product, SequenceMetadata
from data_trace.canonical.sequence_pack import CameraImage, SequencePackWriter
from data_trace.exceptions import ConfigurationError, TimestampError
from data_trace.formats.format_boxes import BoxFile, BoxFrame, BoxInstance, BoxObject, BoxPose
from data_trace.formats.format_pack import LidarSweep
from data_trace.geo import LocalEnuFrame, MercatorFrame, decimal_year, matrix_to_quaternion, nearest_rotation
from data_trace.pack.timestamps import TIMESTAMP_PROPERTY, read_timestamps
from data_trace.types.type_ins import InsTypeDeclaration
from data_trace.types.type_pose import SIGMA_FIELDS, TRANSFORM_FIELDS, PoseTypeDeclaration

logger = logging.getLogger()

ADAPTER_NAME = "kitti360"
ADAPTER_VERSION = "0.1.0"
CONFIGURATION_PATH = Path(__file__).with_name("kitti360.yaml")
CLASS_TABLE_RELATIVE = Path("data") / "world" / "class_table.yaml"
INS_MARGIN_NS = 1_000_000_000
POSE_QUALITY_PROVIDED = 1
CAMERA_DATA_DIRECTORIES = {"image_00": "data_rect", "image_01": "data_rect", "image_02": "data_rgb", "image_03": "data_rgb"}
NAN = float("nan")


@dataclass
class Kitti360Options:
    source: Path
    sequence: str
    output: Path
    products: str = "provided"           # provided | none
    first_frame: int | None = None
    last_frame: int | None = None
    cameras: list[str] = field(default_factory=lambda: list(PERSPECTIVE_CAMERAS + FISHEYE_CAMERAS))
    sick: bool = True
    fused_points: bool = True
    class_table: Path | None = None

    def validate(self):
        if self.products not in ("provided", "none"):
            raise ConfigurationError(f"products must be \"provided\" or \"none\", not \"{self.products}\"")
        unknown = set(self.cameras) - set(CAMERA_DATA_DIRECTORIES)
        if unknown:
            raise ConfigurationError(f"Unknown cameras {sorted(unknown)}")


@dataclass
class Kitti360Configuration:
    source_version: str
    mercator: MercatorFrame
    geoid_undulation_m: float
    local_frame: LocalEnuFrame
    imu_translation: tuple[float, float, float]
    imu_note: str
    class_mapping: dict[str, str]
    class_ids: dict[str, int]

    def class_of_label_id(self) -> np.ndarray:
        """
        A lookup table from KITTI-360 label id (0–255) to Avis class id; unknown ids map to class 0
        """
        table = np.zeros(256, dtype=np.uint8)
        for label in LABELS:
            if label.id >= 0:
                table[label.id] = self.class_ids[self.class_mapping[label.name]]
        return table


def find_class_table(start: Path) -> Path:
    for directory in [start, *start.parents]:
        candidate = directory / CLASS_TABLE_RELATIVE
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"Could not find {CLASS_TABLE_RELATIVE.as_posix()} above \"{start}\"")


def load_configuration(class_table: Path | None = None, path: Path = CONFIGURATION_PATH) -> Kitti360Configuration:
    with open(path, encoding="utf-8") as file:
        document = yaml.safe_load(file)
    if document.get("kitti360_adapter") != 1:
        raise ConfigurationError(f"\"{path}\" isn't a kitti360 adapter configuration of version 1")
    with open(class_table or find_class_table(Path(__file__).resolve().parent), encoding="utf-8") as file:
        class_ids = {entry["name"]: int(entry["id"]) for entry in yaml.safe_load(file)["classes"]}

    mapping = document["class_mapping"]
    missing = sorted(label.name for label in LABELS if label.name not in mapping)
    if missing:
        raise ConfigurationError(f"The class mapping misses the KITTI-360 labels {missing}")
    unknown = sorted({name for name in mapping.values() if name not in class_ids})
    if unknown:
        raise ConfigurationError(f"The class mapping names classes the class table doesn't have: {unknown}")

    mercator = document["mercator"]
    return Kitti360Configuration(
        source_version=document["source_version"],
        mercator=MercatorFrame(scale_latitude_deg=mercator["origin_latitude_deg"],
                               origin_latitude_deg=mercator["origin_latitude_deg"],
                               origin_longitude_deg=mercator["origin_longitude_deg"]),
        geoid_undulation_m=float(document["geoid_undulation_m"]),
        local_frame=LocalEnuFrame(latitude_deg=mercator["origin_latitude_deg"],
                                  longitude_deg=mercator["origin_longitude_deg"],
                                  height_m=float(document["local_frame_height_m"])),
        imu_translation=tuple(float(value) for value in document["imu_in_vehicle"]["translation"]),
        imu_note=document["imu_in_vehicle"].get("note", ""),
        class_mapping=mapping, class_ids=class_ids)


class FrameConverter:
    """
    KITTI-360's Mercator frame → the pack's local ENU frame, for points and for transforms
    """

    def __init__(self, configuration: Kitti360Configuration):
        self._mercator = configuration.mercator
        self._local = configuration.local_frame
        self._undulation = configuration.geoid_undulation_m

    def points(self, mercator_points: np.ndarray) -> np.ndarray:
        mercator_points = np.asarray(mercator_points, dtype=np.float64)
        latitude, longitude = self._mercator.to_latitude_longitude(mercator_points[..., 0], mercator_points[..., 1])
        return self._local.from_geodetic(latitude, longitude, mercator_points[..., 2] + self._undulation)

    def jacobian(self, mercator_point: np.ndarray, step_m: float = 1.0) -> np.ndarray:
        """
        d(local ENU) / d(Mercator) at a point, by central differences: Mercator's metre isn't the ground's (it projects
        a sphere of the ellipsoid's semi-major axis and scales by the cosine of one latitude), so lengths and angles
        are carried over through this map rather than copied
        """
        mercator_point = np.asarray(mercator_point, dtype=np.float64)
        offsets = np.eye(3) * step_m
        return (self.points(mercator_point + offsets) - self.points(mercator_point - offsets)).T / (2 * step_m)

    def transform(self, mercator_transform: np.ndarray, orthonormal: bool = True) -> np.ndarray:
        """
        A body → Mercator transform as body → local ENU: the origin exactly, the axes through the Jacobian; the rotation
        is re-orthonormalised when asked (poses), kept as it is otherwise (boxes, whose axes carry their size)
        """
        mercator_transform = np.asarray(mercator_transform, dtype=np.float64)
        translation = mercator_transform[:3, 3]
        linear = self.jacobian(translation) @ mercator_transform[:3, :3]
        result = np.eye(4)
        result[:3, :3] = nearest_rotation(linear) if orthonormal else linear
        result[:3, 3] = self.points(translation)
        return result


class Kitti360Layout:
    def __init__(self, root: Path, sequence: str):
        self.root = root
        self.sequence = sequence
        extract = sequence.replace("_sync", "_extract")
        self.calibration = root / "calibration"
        self.poses = root / "data_poses" / sequence / "poses.txt"
        self.oxts_sync = next((path for path in (root / "data_poses_oxts" / sequence / "oxts", root / "data_poses" / sequence / "oxts")
                               if (path / "timestamps.txt").is_file()), None)
        self.oxts_extract = root / "data_poses_oxts" / extract / "oxts"
        self.velodyne = root / "data_3d_raw" / sequence / "velodyne_points"
        self.sick = root / "data_3d_raw" / sequence / "sick_points"
        self.boxes = root / "data_3d_bboxes" / "train" / f"{sequence}.xml"
        self.static_points = root / "data_3d_semantics" / "train" / sequence / "static"

    def camera(self, camera: str) -> Path:
        return self.root / "data_2d_raw" / self.sequence / camera

    def camera_data(self, camera: str) -> Path:
        return self.camera(camera) / CAMERA_DATA_DIRECTORIES[camera]


def _increasing(stream: str, items: list[tuple[int, object]]) -> list[tuple[int, object]]:
    """
    Drops records whose timestamp doesn't increase (KITTI-360's logs have a few), with a warning
    """
    kept: list[tuple[int, object]] = []
    for timestamp, item in items:
        if kept and timestamp <= kept[-1][0]:
            continue
        kept.append((timestamp, item))
    if len(kept) != len(items):
        logger.warning(f"{stream}: dropped {len(items) - len(kept)} records whose timestamps don't increase")
    return kept


def _frame_files(directory: Path, suffix: str) -> dict[int, Path]:
    files = {}
    for path in sorted(directory.glob(f"*{suffix}")):
        try:
            files[int(path.stem)] = path
        except ValueError:
            continue
    return files


def read_poses(path: Path) -> dict[int, np.ndarray]:
    """
    poses.txt: per line a frame index and the 3 × 4 pose-frame → Mercator transform, row-major
    """
    poses = {}
    for line_number, line in enumerate(path.read_text().splitlines(), start=1):
        values = line.split()
        if not values:
            continue
        if len(values) != 13:
            raise ConfigurationError(f"\"{path.name}\" line {line_number}: expected a frame and 12 values")
        transform = np.eye(4)
        transform[:3, :] = np.asarray([float(value) for value in values[1:]]).reshape(3, 4)
        poses[int(values[0])] = transform
    return poses


PLY_TYPES = {"float": "<f4", "double": "<f8", "uchar": "u1", "char": "i1", "ushort": "<u2", "short": "<i2",
             "uint": "<u4", "int": "<i4"}


def read_ply(path: Path) -> np.ndarray:
    """
    A binary little-endian PLY with one vertex element, as a structured array
    """
    with open(path, "rb") as file:
        header = []
        while (line := file.readline()) and line.strip() != b"end_header":
            header.append(line.decode("ascii").strip())
        offset = file.tell()
    if not header or header[0] != "ply" or "format binary_little_endian 1.0" not in header:
        raise ConfigurationError(f"\"{path.name}\" isn't a binary little-endian PLY")
    count, fields = 0, []
    for line in header:
        parts = line.split()
        if parts[0] == "element":
            if parts[1] != "vertex":
                raise ConfigurationError(f"\"{path.name}\" has an element other than vertices")
            count = int(parts[2])
        elif parts[0] == "property":
            fields.append((parts[2], PLY_TYPES[parts[1]]))
    return np.fromfile(path, dtype=np.dtype(fields), count=count, offset=offset)


def ply_frame_range(path: Path) -> tuple[int, int]:
    first, last = path.stem.split("_")
    return int(first), int(last)


class Kitti360Adapter:
    def __init__(self, options: Kitti360Options, configuration: Kitti360Configuration | None = None):
        options.validate()
        self.options = options
        self.configuration = configuration or load_configuration(class_table=options.class_table)
        self.layout = Kitti360Layout(options.source, options.sequence)
        self.converter = FrameConverter(self.configuration)
        self.vehicle_to_pose = np.linalg.inv(pose_to_vehicle(self.configuration.imu_translation))
        self.provided = options.products == "provided"

    def run(self) -> SequencePackWriter:
        layout, options = self.layout, self.options
        writer = SequencePackWriter(directory=options.output / options.sequence)
        products: dict[str, Product] = {}

        frames, frame_source = self._frames()
        frame_timestamps = dict(frames)
        first_frame = frames[0][0]

        poses = {}
        if self.provided and layout.poses.is_file():
            poses = {frame: transform for frame, transform in read_poses(layout.poses).items() if frame in frame_timestamps}
        writer.write_frames(
            timestamps=[timestamp for _, timestamp in frames], has_pose=[frame in poses for frame, _ in frames],
            first_frame=first_frame, rate_hz=10.0, source=frame_source)
        if poses:
            writer.write_stream(name="poses", type_declaration=PoseTypeDeclaration(),
                                records=self._pose_records(poses, frame_timestamps), rate_hz=10.0)
            products["poses"] = Product(source=self._relative(layout.poses), caveats=[
                "KITTI-360's optimised IMU poses; the vehicle origin uses the configured IMU position (kitti360.yaml)",
                f"heights are OXTS altitudes plus one geoid undulation of {self.configuration.geoid_undulation_m} m",
                "no uncertainty: sigma is NaN"])

        streams: dict[str, str] = {}
        time_range = (frames[0][1] - INS_MARGIN_NS, frames[-1][1] + INS_MARGIN_NS)
        if (layout.oxts_extract / "timestamps.txt").is_file():
            writer.write_stream(name="ins", type_declaration=InsTypeDeclaration(), records=self._ins_records(time_range), rate_hz=100.0)
            streams["oxts"] = "ins"
        if (layout.velodyne / "timestamps.txt").is_file():
            writer.write_lidar_stream(name="velodyne", sweeps=self._velodyne_sweeps(frame_timestamps), rate_hz=10.0)
            streams["velodyne"] = "velodyne"
        if options.sick and (layout.sick / "timestamps.txt").is_file():
            writer.write_lidar_stream(name="sick", sweeps=self._sick_sweeps(time_range))
            streams["sick"] = "sick"
        for camera in options.cameras:
            if (layout.camera(camera) / "timestamps.txt").is_file() and layout.camera_data(camera).is_dir():
                writer.write_camera_stream(name=camera, images=self._camera_images(camera, frame_timestamps), rate_hz=10.0)
                streams[camera] = camera

        if self.provided and layout.boxes.is_file():
            writer.write_boxes(self._boxes(frames))
            products["boxes"] = Product(source=self._relative(layout.boxes), caveats=[
                "dynamic objects have a box only in the frames KITTI-360 annotated",
                "semantic_id is KITTI-360's label id; classes are mapped by kitti360.yaml"])
        if self.provided and options.fused_points and layout.static_points.is_dir():
            files = self._point_files(first_frame, frames[-1][0])
            if files:
                writer.write_point_tiles(self._point_tiles(files, writer.directory / "pointcloud" / ".work"))
                source = self._relative(layout.static_points)
                products["fused_points"] = Product(source=source, caveats=[
                    "static points only, in the PLY windows that overlap the packed frames",
                    "normals estimated from 16 neighbours; KITTI-360 gives none"])
                products["labels"] = Product(source=source, caveats=[
                    "KITTI-360's labels mapped onto Avis classes by kitti360.yaml; KITTI-360 has no kerb class"])

        writer.write_rig(build_rig(layout.calibration, self.configuration.imu_translation, streams, self.configuration.imu_note))

        geo_frame = self.configuration.local_frame.as_geo_frame()
        geo_frame["converted_from"] = dict(self.configuration.mercator.as_geo_frame(),
                                           heights="above mean sea level",
                                           geoid_undulation_m=self.configuration.geoid_undulation_m)
        writer.finish(SequenceMetadata(
            dataset="kitti360", sequence=options.sequence, source_version=self.configuration.source_version,
            adapter_name=ADAPTER_NAME, adapter_version=ADAPTER_VERSION,
            epoch=round(decimal_year(frames[0][1]), 2), geo_frame=geo_frame,
            split="train" if layout.boxes.is_file() or layout.static_points.is_dir() else "test",
            products=products))
        return writer

    def _relative(self, path: Path) -> str:
        return path.relative_to(self.layout.root).as_posix()

    def _in_window(self, frame: int) -> bool:
        first, last = self.options.first_frame, self.options.last_frame
        return (first is None or frame >= first) and (last is None or frame <= last)

    def _frames(self) -> tuple[list[tuple[int, int]], str | None]:
        reference = self.layout.camera("image_00") / "timestamps.txt"
        if reference.is_file():
            path, source = reference, None
        elif self.layout.oxts_sync is not None:
            path, source = self.layout.oxts_sync / "timestamps.txt", "oxts_sync"
            logger.warning("No image_00 timestamps (data_2d_raw): the frames use the frame-synchronised OXTS timestamps")
        else:
            raise FileNotFoundError(f"Neither image_00 nor synchronised OXTS timestamps for {self.layout.sequence}")
        frames = [(frame, timestamp) for frame, timestamp in enumerate(read_timestamps(path)) if self._in_window(frame)]
        if not frames:
            raise ConfigurationError("The frame window holds no frames")
        if any(later[1] <= earlier[1] for earlier, later in zip(frames, frames[1:])):
            raise TimestampError(f"The reference timeline \"{path}\" doesn't increase")
        return frames, source

    def _pose_records(self, poses: dict[int, np.ndarray], frame_timestamps: dict[int, int]) -> list[dict]:
        records = []
        for frame in sorted(poses):
            vehicle_to_local = self.converter.transform(poses[frame]) @ self.vehicle_to_pose
            record = {TIMESTAMP_PROPERTY: frame_timestamps[frame], "quality": POSE_QUALITY_PROVIDED}
            record.update(zip(TRANSFORM_FIELDS, vehicle_to_local[:3, :].reshape(-1)))
            record.update(dict.fromkeys(SIGMA_FIELDS, NAN))
            records.append(record)
        return records

    def _ins_records(self, time_range: tuple[int, int]) -> list[dict]:
        timestamps = read_timestamps(self.layout.oxts_extract / "timestamps.txt")
        files = _frame_files(self.layout.oxts_extract / "data", ".txt")
        reader = OxtsFormat()
        items = []
        for index, timestamp in enumerate(timestamps):
            if time_range[0] <= timestamp <= time_range[1] and index in files:
                items.append((timestamp, index))
        records = []
        for timestamp, index in _increasing("ins", items):
            bag = reader.read(files[index])
            record = dict(bag._properties)
            record[TIMESTAMP_PROPERTY] = timestamp
            records.append(record)
        return records

    def _velodyne_sweeps(self, frame_timestamps: dict[int, int]) -> Iterator[tuple[int, LidarSweep]]:
        timestamps = read_timestamps(self.layout.velodyne / "timestamps.txt")
        files = _frame_files(self.layout.velodyne / "data", ".bin")
        items = [(timestamps[frame], frame) for frame in sorted(files) if frame in frame_timestamps and frame < len(timestamps)]
        for timestamp, frame in _increasing("velodyne", items):
            points = np.fromfile(files[frame], dtype="<f4").reshape(-1, 4)
            yield timestamp, LidarSweep(positions=points[:, :3], intensity=points[:, 3])

    def _sick_sweeps(self, time_range: tuple[int, int]) -> Iterator[tuple[int, LidarSweep]]:
        timestamps = read_timestamps(self.layout.sick / "timestamps.txt")
        files = _frame_files(self.layout.sick / "data", ".bin")
        items = [(timestamps[index], index) for index in sorted(files)
                 if index < len(timestamps) and time_range[0] <= timestamps[index] <= time_range[1]]
        for timestamp, index in _increasing("sick", items):
            pairs = np.fromfile(files[index], dtype="<f4").reshape(-1, 2)
            positions = np.column_stack([np.zeros(len(pairs), np.float32), -pairs[:, 0], pairs[:, 1]])
            yield timestamp, LidarSweep(positions=positions)

    def _camera_images(self, camera: str, frame_timestamps: dict[int, int]) -> Iterator[CameraImage]:
        timestamps = read_timestamps(self.layout.camera(camera) / "timestamps.txt")
        files = _frame_files(self.layout.camera_data(camera), ".png")
        items = [(timestamps[frame], frame) for frame in sorted(files) if frame in frame_timestamps and frame < len(timestamps)]
        for timestamp, frame in _increasing(camera, items):
            yield CameraImage(timestamp_ns=timestamp, data=files[frame].read_bytes())

    def _box_pose(self, mercator_transform: np.ndarray) -> BoxPose:
        local = self.converter.transform(mercator_transform, orthonormal=False)
        linear = local[:3, :3]
        extent = np.linalg.norm(linear, axis=0)
        rotation = nearest_rotation(linear / extent)
        return BoxPose(center=tuple(float(value) for value in local[:3, 3]),
                       extent=tuple(float(value) for value in extent), rotation=matrix_to_quaternion(rotation))

    def _boxes(self, frames: list[tuple[int, int]]) -> BoxFile:
        frame_timestamps = dict(frames)
        first, last = frames[0][0], frames[-1][0]
        class_ids, mapping = self.configuration.class_ids, self.configuration.class_mapping
        static: dict[int, BoxObject] = {}
        dynamic: dict[int, dict[int, BoxPose]] = {}
        dynamic_labels: dict[int, tuple[int, int, int]] = {}
        for element in ElementTree.parse(self.layout.boxes).getroot():
            label = BY_KITTI_ID.get(int(element.findtext("semanticId")))
            if label is None:
                logger.warning(f"Box {element.findtext('index')}: unknown semanticId {element.findtext('semanticId')}")
                continue
            instance_id = int(element.findtext("instanceId"))
            object_id = label.id * 1000 + instance_id
            values = np.asarray([float(value) for value in element.find("transform").findtext("data").split()])
            transform = values.reshape(4, 4)
            class_id = class_ids[mapping[label.name]]
            if element.findtext("dynamic").strip() == "1":
                frame = int(element.findtext("timestamp"))
                if frame not in frame_timestamps:
                    continue
                dynamic.setdefault(object_id, {}).setdefault(frame, self._box_pose(transform))
                dynamic_labels[object_id] = (class_id, label.id, instance_id)
            else:
                start, end = int(element.findtext("start_frame")), int(element.findtext("end_frame"))
                if end < first or start > last or object_id in static:
                    continue
                static[object_id] = BoxObject(object_id=object_id, class_id=class_id, semantic_id=label.id,
                                              instance_id=instance_id, pose=self._box_pose(transform))

        clashes = sorted(set(static) & set(dynamic))
        if clashes:
            logger.warning(f"Boxes: {len(clashes)} ids are both static and dynamic; the static boxes are dropped")
            for object_id in clashes:
                del static[object_id]
        objects = list(static.values())
        for object_id, instances in dynamic.items():
            class_id, semantic_id, instance_id = dynamic_labels[object_id]
            objects.append(BoxObject(object_id=object_id, class_id=class_id, semantic_id=semantic_id,
                                     instance_id=instance_id, pose=instances[min(instances)], dynamic=True))
        box_frames = [
            BoxFrame(timestamp_ns=timestamp, instances=tuple(
                BoxInstance(object_id=object_id, pose=instances[frame])
                for object_id, instances in sorted(dynamic.items()) if frame in instances))
            for frame, timestamp in frames]
        return BoxFile(objects=objects, frames=box_frames)

    def _point_files(self, first: int, last: int) -> list[Path]:
        files = []
        for path in sorted(self.layout.static_points.glob("*.ply")):
            start, end = ply_frame_range(path)
            if end >= first and start <= last:
                files.append(path)
        return files

    def _point_tiles(self, files: list[Path], work: Path):
        tiler = FusedPointTiler(work)
        classes = self.configuration.class_of_label_id()
        for path in files:
            logger.info(f"Fused points: {path.name}")
            points = read_ply(path)
            positions = self.converter.points(np.column_stack([points["x"], points["y"], points["z"]]).astype(np.float64))
            labels = classes[np.clip(points["semantic"], 0, 255)]
            unknown = ~np.isin(points["semantic"], list(BY_ID))
            labels[unknown] = 0
            tiler.add(positions=positions, colours=np.column_stack([points["red"], points["green"], points["blue"]]),
                      labels=labels, confidence=points["confidence"])
        return tiler.tiles()
