"""What a canonical recording (04b §2.2) has: its manifest and rig, read without opening any stream.

The plan step (``plan.py``) decides every stage's mode from this inventory, so it reads only
``manifest.yaml`` and ``rig.yaml`` of the sequence pack that data-trace's ``dt ingest`` wrote (04 §4.7,
§4.8). Stages never see the source's format: the adapter's name is shown, not used (04b §2.3).
"""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path

import yaml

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

    @property
    def name(self) -> str:
        return f"{self.dataset} {self.sequence}"

    def product(self, name: str) -> Product | None:
        return self.products.get(name)

    def sensors_of_kind(self, kind: str, packed_only: bool = True) -> list[Sensor]:
        return [sensor for sensor in self.sensors.values() if sensor.kind == kind and (sensor.packed or not packed_only)]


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
            has_boxes="boxes" in manifest, has_pointcloud="pointcloud" in manifest)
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
        sensors[sensor_id] = Sensor(
            id=str(sensor_id), kind=kind, stream=stream, model=entry.get("model"),
            time_source=str(entry.get("time_source", "unknown")), latency_s=float(entry.get("latency_s", 0.0)),
            properties=dict(entry.get("properties") or {}), channels=channels)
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
