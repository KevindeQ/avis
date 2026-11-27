"""A canonical recording (04b §2.2): its manifest and rig, and readers for its streams.

The plan step (``plan.py``) decides every stage's mode from the inventory alone, so loading reads only
``manifest.yaml`` and ``rig.yaml`` of the sequence pack that data-trace's ``dt ingest`` wrote (04 §4.7,
§4.8). The stages read the streams, boxes and fused points through the methods here, with data-trace's
readers, in the pack's geo frame. Stages never see the source's format: the adapter's name is shown,
not used (04b §2.3).
"""

from __future__ import annotations

from collections.abc import Iterator
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
import yaml

from avis_world.geo import Geodetic, RigidTransform, enu_basis, to_ecef

SENSOR_KINDS = ("camera", "lidar", "imu", "gnss", "ins", "wheel_odometry")
LIDAR_CHANNELS = ("intensity", "ring", "time_offset")


class RecordingError(ValueError):
    pass


@dataclass(frozen=True)
class Product:
    """A provided product (04b §2.2): where the adapter took it from, and what to beware of."""

    name: str
    source: str
    caveats: tuple[str, ...]


@dataclass(frozen=True)
class Sensor:
    id: str
    kind: str
    stream: str | None  # the pack's stream of this sensor; None when it wasn't packed
    model: str | None
    time_source: str
    latency_s: float
    properties: dict
    channels: tuple[str, ...] = ()  # a lidar stream's per-point channels (04 §4.2)
    extrinsics: RigidTransform = field(default_factory=RigidTransform.identity)  # sensor → vehicle

    @property
    def packed(self) -> bool:
        return self.stream is not None

    @property
    def spinning(self) -> bool:
        """A lidar with several beams turning at a rate: its point times can be spread by azimuth (04b §2.5)."""
        return self.kind == "lidar" and int(self.properties.get("beams", 0)) > 1 and "rate_hz" in self.properties

    def describe(self) -> str:
        details = [self.model] if self.model else []
        if self.kind == "lidar":
            details.append(", ".join(self.channels) if self.channels else "no per-point channels")
        if not self.packed:
            details.append("not packed")
        return f"{self.kind} {self.id}" + (f" ({'; '.join(details)})" if details else "")


@dataclass
class Recording:
    directory: Path
    dataset: str
    sequence: str
    adapter: str
    epoch: float
    geo_frame: dict
    frames: dict | None
    products: dict[str, Product]
    streams: dict[str, dict]
    sensors: dict[str, Sensor] = field(default_factory=dict)
    has_rig: bool = False
    has_boxes: bool = False
    has_pointcloud: bool = False
    boxes_file: str = "boxes.avb"
    pointcloud_file: str = "pointcloud/tiles.avt"

    @property
    def name(self) -> str:
        return f"{self.dataset} {self.sequence}"

    def product(self, name: str) -> Product | None:
        return self.products.get(name)

    def sensors_of_kind(self, kind: str, packed_only: bool = True) -> list[Sensor]:
        return [sensor for sensor in self.sensors.values() if sensor.kind == kind and (sensor.packed or not packed_only)]

    # --- reading the data (data-trace's readers; everything in the pack's geo frame)

    def geo_frame_to_ecef(self) -> RigidTransform:
        """The pack's geo frame → ECEF. Packs hold no projection: the frame is ``local_enu`` (04 §4.7)."""
        if self.geo_frame.get("kind") != "local_enu":
            raise RecordingError(f"{self.directory}: geo frame {self.geo_frame.get('kind')!r} isn't local_enu")
        origin = self.geo_frame["origin"]
        point = Geodetic(float(origin["latitude_deg"]), float(origin["longitude_deg"]), float(origin.get("height_m", 0.0)))
        return RigidTransform(enu_basis(point), to_ecef(point))

    def read_poses(self) -> PoseRecords:
        from data_trace.formats.pack_reader import read_pack_file
        from data_trace.types.type_pose import PoseTypeDeclaration, SIGMA_FIELDS, TRANSFORM_FIELDS

        if "poses" not in self.streams:
            raise RecordingError(f"{self.directory}: no poses stream")
        records = _single_stream(read_pack_file(self.directory / self.streams["poses"]["file"])).as_dicts(PoseTypeDeclaration())
        count = len(records)
        transforms = np.array([[record[name] for name in TRANSFORM_FIELDS] for record in records], dtype=np.float64).reshape(count, 3, 4)
        return PoseRecords(
            times_ns=np.array([record["timestamp_ns"] for record in records], dtype=np.int64),
            rotations=transforms[:, :, :3].copy(), positions=transforms[:, :, 3].copy(),
            quality=np.array([record["quality"] for record in records], dtype=np.uint8),
            sigma=np.array([[record[name] for name in SIGMA_FIELDS] for record in records], dtype=np.float32).reshape(count, 6))

    def read_sweeps(self, sensor: Sensor) -> Iterator[tuple[int, object]]:
        """``(timestamp_ns, LidarSweep)`` of a lidar, in timestamp order; positions in the sensor frame."""
        from data_trace.formats.format_pack import LidarSweep
        from data_trace.formats.pack_reader import BlobReader, read_pack_file
        from data_trace.types.type_blob_index import LidarIndexTypeDeclaration

        entry = self.streams[sensor.stream]
        index = _single_stream(read_pack_file(self.directory / entry["file"])).as_dicts(LidarIndexTypeDeclaration())
        blobs = BlobReader(self.directory / entry["blob"])
        for record, payload in zip(index, blobs.payloads(index)):
            yield record["timestamp_ns"], LidarSweep.decode(payload)

    def read_boxes(self):
        """The box file (data-trace's ``BoxFile``), or None without one."""
        from data_trace.formats.format_boxes import read_box_file

        return read_box_file(self.directory / self.boxes_file) if self.has_boxes else None

    def read_fused_points(self) -> FusedPoints | None:
        """Every provided fused point (04 §4.6), tile by tile in the index's order; None without them."""
        from data_trace.formats.format_point_tiles import read_point_tile, read_point_tile_index

        if not self.has_pointcloud:
            return None
        index_path = self.directory / self.pointcloud_file
        _, entries = read_point_tile_index(index_path)
        parts = [read_point_tile(index_path.parent / entry.file_name) for entry in entries]
        if not parts:
            return FusedPoints(np.zeros((0, 3)), np.zeros((0, 3), np.uint8), np.zeros(0, np.uint8), np.zeros((0, 3)))
        return FusedPoints(*(np.concatenate([part[i] for part in parts]) for i in range(4)))


@dataclass
class PoseRecords:
    """The pack's pose stream: vehicle → geo frame per record."""

    times_ns: np.ndarray  # n i64
    rotations: np.ndarray  # n × 3 × 3
    positions: np.ndarray  # n × 3
    quality: np.ndarray  # n u8
    sigma: np.ndarray  # n × 6 f32


@dataclass
class FusedPoints:
    positions: np.ndarray  # n × 3 f64, the pack's geo frame
    colours: np.ndarray  # n × 3 u8
    classes: np.ndarray  # n u8, Avis class ids
    normals: np.ndarray  # n × 3


def _single_stream(pack):
    if len(pack.streams) != 1:
        raise RecordingError(f"expected one stream in a pack file, found {len(pack.streams)}")
    return pack.streams[0]


def load_recording(directory: Path) -> Recording:
    """Reads a sequence pack's manifest and rig. Raises RecordingError for a pack that isn't one."""
    directory = Path(directory)
    manifest_path = directory / "manifest.yaml"
    if not manifest_path.is_file():
        raise RecordingError(f"{directory}: no manifest.yaml; is this a sequence pack written by dt ingest?")
    manifest = _read_yaml(manifest_path)
    if not isinstance(manifest, dict) or manifest.get("avis_pack") != 2:
        raise RecordingError(f"{manifest_path}: not a sequence pack manifest (expected avis_pack: 2)")

    try:
        adapter = manifest["adapter"]["name"]
        streams = manifest.get("streams") or {}
        products = {
            name: Product(name=name, source=str(entry.get("source", "")), caveats=tuple(entry.get("caveats") or ()))
            for name, entry in (manifest.get("products") or {}).items()
        }
        recording = Recording(
            directory=directory, dataset=str(manifest["dataset"]), sequence=str(manifest["sequence"]),
            adapter=str(adapter), epoch=float(manifest["epoch"]), geo_frame=dict(manifest["geo_frame"]),
            frames=manifest.get("frames"), products=products, streams=dict(streams),
            has_boxes="boxes" in manifest, has_pointcloud="pointcloud" in manifest,
            boxes_file=str((manifest.get("boxes") or {}).get("file", "boxes.avb")),
            pointcloud_file=str((manifest.get("pointcloud") or {}).get("file", "pointcloud/tiles.avt")))
    except (KeyError, TypeError, AttributeError) as error:
        raise RecordingError(f"{manifest_path}: malformed manifest ({error!r})") from None

    rig_entry = manifest.get("rig")
    if rig_entry is not None:
        rig_path = directory / rig_entry["file"]
        if not rig_path.is_file():
            raise RecordingError(f"{manifest_path}: names {rig_entry['file']}, which doesn't exist")
        recording.sensors = _read_sensors(rig_path, streams)
        recording.has_rig = True

    _check_products(recording, manifest_path)
    return recording


def _read_yaml(path: Path):
    with open(path, encoding="utf-8") as file:
        return yaml.safe_load(file)


def _read_sensors(path: Path, streams: dict) -> dict[str, Sensor]:
    document = _read_yaml(path)
    if not isinstance(document, dict) or document.get("avis_rig") != 1:
        raise RecordingError(f"{path}: not a rig file (expected avis_rig: 1)")
    sensors = {}
    for sensor_id, entry in (document.get("sensors") or {}).items():
        kind = entry.get("kind")
        if kind not in SENSOR_KINDS:
            raise RecordingError(f"{path}: sensor {sensor_id} has unknown kind {kind!r}")
        stream = entry.get("stream")
        if stream is not None and stream not in streams:
            raise RecordingError(f"{path}: sensor {sensor_id} names stream {stream!r}, which the manifest doesn't list")
        channels = tuple(streams[stream].get("channels") or ()) if stream is not None else ()
        extrinsics = entry.get("extrinsics") or {}
        sensors[sensor_id] = Sensor(
            id=str(sensor_id), kind=kind, stream=stream, model=entry.get("model"),
            time_source=str(entry.get("time_source", "unknown")), latency_s=float(entry.get("latency_s", 0.0)),
            properties=dict(entry.get("properties") or {}), channels=channels,
            extrinsics=RigidTransform.from_quaternion(extrinsics.get("rotation", (1.0, 0.0, 0.0, 0.0)),
                                                      extrinsics.get("translation", (0.0, 0.0, 0.0))))
    return sensors


def _check_products(recording: Recording, manifest_path: Path):
    """A declared product must have its data in the pack (04 §4.7): poses a stream, boxes a box file, fused points tiles."""
    missing = []
    if "poses" in recording.products and "poses" not in recording.streams:
        missing.append("poses without a poses stream")
    if "boxes" in recording.products and not recording.has_boxes:
        missing.append("boxes without a box file")
    if "fused_points" in recording.products and not recording.has_pointcloud:
        missing.append("fused_points without point tiles")
    if "labels" in recording.products and "fused_points" not in recording.products:
        missing.append("labels without the fused points that carry them")
    if missing:
        raise RecordingError(f"{manifest_path}: declares {'; '.join(missing)}")
