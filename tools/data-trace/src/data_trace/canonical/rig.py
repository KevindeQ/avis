"""
The rig of a canonical recording (rig.yaml; docs/design/04-scenario-and-dataset.md §4.8, 04b §2.2): per sensor its id,
kind, model and intrinsics, extrinsics to the vehicle frame in Avis's convention, time source and latency, and kind-specific
properties.

Conventions (04a §2.2): the vehicle frame has its origin at the rear-axle centre on the ground, x forward, y left, z up. A
sensor frame has x along the boresight (a camera's viewing direction, a lidar's 0° azimuth), y left, z up; a camera's
optical axes (z forward, x right, y down) exist only inside its model. `extrinsics` is the sensor → vehicle transform:
`translation` in metres and `rotation` as a unit quaternion (w, x, y, z), w ≥ 0.
"""

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import numpy as np
import yaml

from data_trace.exceptions import PackFormatError
from data_trace.geo import matrix_to_quaternion

RIG_FILE_NAME = "rig.yaml"
RIG_VERSION = 1
SENSOR_KINDS = ("camera", "lidar", "imu", "gnss", "ins", "wheel_odometry")
TIME_SOURCES = ("sensor", "host", "gnss", "unknown")

# The parameters of each camera model, in the order rig.yaml lists them
CAMERA_MODELS: dict[str, tuple[str, ...]] = {
    # Brown–Conrady distortion: radial k1, k2, k3, tangential p1, p2
    "pinhole": ("width", "height", "fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3"),
    # Mei's unified model (KITTI-360's fisheyes): mirror xi, distortion k1, k2, p1, p2, projection gamma1, gamma2, u0, v0
    "mei": ("width", "height", "xi", "k1", "k2", "p1", "p2", "gamma1", "gamma2", "u0", "v0"),
    "kannala_brandt": ("width", "height", "fx", "fy", "cx", "cy", "k1", "k2", "k3", "k4"),
}

# Optical frame (z forward, x right, y down) → sensor frame (x forward, y left, z up)
OPTICAL_TO_SENSOR = np.array([[0.0, 0.0, 1.0], [-1.0, 0.0, 0.0], [0.0, -1.0, 0.0]])


@dataclass
class Extrinsics:
    """
    Sensor → vehicle
    """
    translation: tuple[float, float, float]
    rotation: tuple[float, float, float, float]
    uncertainty: dict[str, float] | None = None

    @staticmethod
    def from_matrix(transform: np.ndarray) -> "Extrinsics":
        transform = np.asarray(transform, dtype=np.float64)
        return Extrinsics(translation=tuple(float(value) for value in transform[:3, 3]),
                          rotation=matrix_to_quaternion(transform[:3, :3]))

    def matrix(self) -> np.ndarray:
        w, x, y, z = self.rotation
        transform = np.eye(4)
        transform[:3, :3] = [
            [1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)],
        ]
        transform[:3, 3] = self.translation
        return transform


@dataclass
class Sensor:
    id: str
    kind: str
    extrinsics: Extrinsics
    model: str | None = None
    intrinsics: dict[str, float] | None = None
    stream: str | None = None  # the pack's stream of this sensor, if it was packed
    time_source: str = "unknown"
    latency_s: float = 0.0
    properties: dict[str, Any] = field(default_factory=dict)

    def validate(self):
        if self.kind not in SENSOR_KINDS:
            raise PackFormatError(f"Sensor \"{self.id}\": kind \"{self.kind}\" isn't one of {list(SENSOR_KINDS)}")
        if self.time_source not in TIME_SOURCES:
            raise PackFormatError(f"Sensor \"{self.id}\": time source \"{self.time_source}\" isn't one of {list(TIME_SOURCES)}")
        rotation = np.asarray(self.extrinsics.rotation, dtype=np.float64)
        if rotation.shape != (4,) or abs(np.linalg.norm(rotation) - 1.0) > 1e-9 or rotation[0] < 0:
            raise PackFormatError(f"Sensor \"{self.id}\": the rotation must be a unit quaternion with w ≥ 0")
        if self.kind == "camera":
            if self.model not in CAMERA_MODELS:
                raise PackFormatError(f"Camera \"{self.id}\": model \"{self.model}\" isn't one of {list(CAMERA_MODELS)}")
            expected = set(CAMERA_MODELS[self.model])
            if set(self.intrinsics or {}) != expected:
                raise PackFormatError(f"Camera \"{self.id}\": a {self.model} camera has the intrinsics {sorted(expected)}")


@dataclass
class Rig:
    sensors: list[Sensor]
    vehicle: dict[str, Any] = field(default_factory=dict)  # notes about the vehicle frame, e.g. how its origin was set

    def validate(self):
        ids = [sensor.id for sensor in self.sensors]
        if len(set(ids)) != len(ids):
            raise PackFormatError("Sensor ids must be unique")
        for sensor in self.sensors:
            sensor.validate()

    def sensor(self, sensor_id: str) -> Sensor:
        for sensor in self.sensors:
            if sensor.id == sensor_id:
                return sensor
        raise KeyError(sensor_id)

    def to_document(self) -> dict[str, Any]:
        self.validate()
        sensors = {}
        for sensor in self.sensors:
            entry: dict[str, Any] = {"kind": sensor.kind}
            if sensor.stream is not None:
                entry["stream"] = sensor.stream
            if sensor.model is not None:
                entry["model"] = sensor.model
            if sensor.intrinsics is not None:
                entry["intrinsics"] = {name: _number(sensor.intrinsics[name]) for name in CAMERA_MODELS.get(sensor.model, sensor.intrinsics)}
            extrinsics: dict[str, Any] = {
                "translation": [float(value) for value in sensor.extrinsics.translation],
                "rotation": [float(value) for value in sensor.extrinsics.rotation]}
            if sensor.extrinsics.uncertainty:
                extrinsics["uncertainty"] = dict(sensor.extrinsics.uncertainty)
            entry["extrinsics"] = extrinsics
            entry["time_source"] = sensor.time_source
            entry["latency_s"] = float(sensor.latency_s)
            if sensor.properties:
                entry["properties"] = sensor.properties
            sensors[sensor.id] = entry
        document: dict[str, Any] = {"avis_rig": RIG_VERSION}
        if self.vehicle:
            document["vehicle"] = self.vehicle
        document["sensors"] = sensors
        return document

    @staticmethod
    def from_document(document: dict[str, Any]) -> "Rig":
        if not isinstance(document, dict) or document.get("avis_rig") != RIG_VERSION:
            raise PackFormatError(f"Not a rig of version {RIG_VERSION}")
        sensors = []
        for sensor_id, entry in (document.get("sensors") or {}).items():
            known = {"kind", "stream", "model", "intrinsics", "extrinsics", "time_source", "latency_s", "properties"}
            if set(entry) - known:
                raise PackFormatError(f"Sensor \"{sensor_id}\" has unknown keys {sorted(set(entry) - known)}")
            extrinsics = entry["extrinsics"]
            sensors.append(Sensor(
                id=sensor_id, kind=entry["kind"], stream=entry.get("stream"), model=entry.get("model"),
                intrinsics=entry.get("intrinsics"),
                extrinsics=Extrinsics(translation=tuple(extrinsics["translation"]), rotation=tuple(extrinsics["rotation"]),
                                      uncertainty=extrinsics.get("uncertainty")),
                time_source=entry.get("time_source", "unknown"), latency_s=entry.get("latency_s", 0.0),
                properties=entry.get("properties") or {}))
        rig = Rig(sensors=sensors, vehicle=document.get("vehicle") or {})
        rig.validate()
        return rig


def _number(value):
    return int(value) if isinstance(value, (int, np.integer)) else float(value)


def dump_rig(rig: Rig) -> str:
    return yaml.safe_dump(rig.to_document(), sort_keys=False, default_flow_style=None, width=200, allow_unicode=True)


def load_rig(path: Path) -> Rig:
    with open(path, encoding="utf-8") as file:
        return Rig.from_document(yaml.safe_load(file))
