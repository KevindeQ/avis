"""
KITTI-360's calibration → the rig (04 §4.8). Frames:

- P, KITTI-360's pose frame (the GPS/IMU, the frame of calib_cam_to_pose.txt and poses.txt): x forward, y right, z down.
- V, Avis's vehicle frame: rear-axle centre on the ground, x forward, y left, z up. P → V turns about x by 180° and
  moves by the configured IMU position.
- Camera optical frames (z forward, x right, y down): calib_cam_to_pose.txt gives raw camera → P; the perspective
  cameras' rectified images use the rectified frame, rectified → raw = R_rect^T (perspective.txt).
- The Velodyne frame is already x forward, y left, z up: Velodyne → P = (image_00 → P) · (image_00 → Velodyne)^-1.
- SICK → Velodyne from calib_sick_to_velo.txt.

Extrinsics in the rig go from Avis sensor frames (x along the boresight, y left, z up) to V.
"""

from pathlib import Path

import numpy as np
import yaml

from data_trace.canonical.rig import OPTICAL_TO_SENSOR, Extrinsics, Rig, Sensor
from data_trace.exceptions import ConfigurationError
from data_trace.geo import nearest_rotation

PERSPECTIVE_CAMERAS = ("image_00", "image_01")
FISHEYE_CAMERAS = ("image_02", "image_03")
POSE_TO_VEHICLE_ROTATION = np.diag([1.0, -1.0, -1.0])


def _transform(values) -> np.ndarray:
    values = np.asarray([float(value) for value in values], dtype=np.float64)
    if values.size != 12:
        raise ConfigurationError(f"A 3 × 4 transform needs 12 values, not {values.size}")
    transform = np.eye(4)
    transform[:3, :] = values.reshape(3, 4)
    # The files round to ten digits; keep the rotations orthonormal
    transform[:3, :3] = nearest_rotation(transform[:3, :3])
    return transform


def _rotation(rotation: np.ndarray) -> np.ndarray:
    transform = np.eye(4)
    transform[:3, :3] = rotation
    return transform


def read_named_transforms(path: Path) -> dict[str, np.ndarray]:
    transforms = {}
    for line in path.read_text().splitlines():
        if ":" in line:
            name, values = line.split(":", 1)
            transforms[name.strip()] = _transform(values.split())
    return transforms


def read_transform(path: Path) -> np.ndarray:
    return _transform(path.read_text().split())


def read_perspective(path: Path) -> dict[str, np.ndarray]:
    entries = {}
    for line in path.read_text().splitlines():
        name, separator, values = line.partition(":")
        if not separator or name.strip() == "calib_time":
            continue
        entries[name.strip()] = np.asarray([float(value) for value in values.split()], dtype=np.float64)
    return entries


def read_mei(path: Path) -> dict:
    # OpenCV's YAML: a "%YAML:1.0" directive that PyYAML doesn't accept
    text = "\n".join(line for line in path.read_text().splitlines() if not line.startswith("%YAML"))
    document = yaml.safe_load(text)
    if document.get("model_type") != "MEI":
        raise ConfigurationError(f"\"{path.name}\" isn't a MEI camera calibration")
    return document


def pose_to_vehicle(imu_translation) -> np.ndarray:
    transform = _rotation(POSE_TO_VEHICLE_ROTATION)
    transform[:3, 3] = imu_translation
    return transform


def optical_to_vehicle(optical_to_pose: np.ndarray, pose_to_vehicle_transform: np.ndarray) -> np.ndarray:
    """
    The extrinsics of a camera: its Avis sensor frame → V
    """
    return pose_to_vehicle_transform @ optical_to_pose @ _rotation(OPTICAL_TO_SENSOR.T)


def build_rig(calibration: Path, imu_translation, streams: dict[str, str], imu_note: str = "") -> Rig:
    """
    The rig from KITTI-360's calibration directory. `streams` maps sensor ids to the pack streams that hold their data.
    """
    pose_vehicle = pose_to_vehicle(imu_translation)
    camera_to_pose = read_named_transforms(calibration / "calib_cam_to_pose.txt")
    camera_to_velodyne = read_transform(calibration / "calib_cam_to_velo.txt")
    velodyne_to_pose = camera_to_pose["image_00"] @ np.linalg.inv(camera_to_velodyne)
    host_clock = "host"
    sensors = [
        # The ins records are in OXTS's output convention (x forward, y left, z up), so the sensor frame isn't P
        Sensor(id="oxts", kind="ins", stream=streams.get("oxts"),
               extrinsics=Extrinsics(translation=tuple(float(value) for value in pose_vehicle[:3, 3]), rotation=(1.0, 0.0, 0.0, 0.0)),
               model="oxts_rt3003", time_source=host_clock,
               properties={"rate_hz": 100.0, "fields": "the 30 OXTS fields as KITTI-360 writes them (04 §4.2)"}),
        Sensor(id="velodyne", kind="lidar", stream=streams.get("velodyne"), model="hdl64e",
               extrinsics=Extrinsics.from_matrix(pose_vehicle @ velodyne_to_pose), time_source=host_clock,
               properties={
                   "beams": 64, "rate_hz": 10.0, "preset": "hdl64e",
                   "intensity_model": "reflectance in [0, 1] as KITTI-360 writes it",
                   "range_compensation": "unknown: whether the _sync sweeps are motion compensated is checked at test step T2 (D-265)",
                   "timestamp": "KITTI-360's sweep timestamp; no per-point time"}),
    ]
    sick_path = calibration / "calib_sick_to_velo.txt"
    if sick_path.is_file():
        sensors.append(Sensor(
            id="sick", kind="lidar", stream=streams.get("sick"), model="lms200",
            extrinsics=Extrinsics.from_matrix(pose_vehicle @ velodyne_to_pose @ read_transform(sick_path)),
            time_source=host_clock,
            properties={"beams": 1, "scan": "a single vertical line; points are (0, −y, z) of the file's (y, z) pairs"}))

    perspective = read_perspective(calibration / "perspective.txt")
    for camera in PERSPECTIVE_CAMERAS:
        number = camera[-2:]
        if camera not in camera_to_pose or f"P_rect_{number}" not in perspective:
            continue
        projection = perspective[f"P_rect_{number}"].reshape(3, 4)
        size = perspective[f"S_rect_{number}"]
        rectified_to_raw = _rotation(nearest_rotation(perspective[f"R_rect_{number}"].reshape(3, 3)).T)
        sensors.append(Sensor(
            id=camera, kind="camera", stream=streams.get(camera), model="pinhole",
            intrinsics={"width": int(size[0]), "height": int(size[1]), "fx": projection[0, 0], "fy": projection[1, 1],
                        "cx": projection[0, 2], "cy": projection[1, 2], "k1": 0.0, "k2": 0.0, "p1": 0.0, "p2": 0.0, "k3": 0.0},
            extrinsics=Extrinsics.from_matrix(optical_to_vehicle(camera_to_pose[camera] @ rectified_to_raw, pose_vehicle)),
            time_source=host_clock, properties={"images": "rectified (data_rect), PNG"}))
    for camera in FISHEYE_CAMERAS:
        path = calibration / f"{camera}.yaml"
        if camera not in camera_to_pose or not path.is_file():
            continue
        mei = read_mei(path)
        distortion, projection = mei["distortion_parameters"], mei["projection_parameters"]
        sensors.append(Sensor(
            id=camera, kind="camera", stream=streams.get(camera), model="mei",
            intrinsics={"width": int(mei["image_width"]), "height": int(mei["image_height"]),
                        "xi": float(mei["mirror_parameters"]["xi"]),
                        "k1": float(distortion["k1"]), "k2": float(distortion["k2"]),
                        "p1": float(distortion["p1"]), "p2": float(distortion["p2"]),
                        "gamma1": float(projection["gamma1"]), "gamma2": float(projection["gamma2"]),
                        "u0": float(projection["u0"]), "v0": float(projection["v0"])},
            extrinsics=Extrinsics.from_matrix(optical_to_vehicle(camera_to_pose[camera], pose_vehicle)),
            time_source=host_clock, properties={"images": "fisheye (data_rgb), PNG"}))

    vehicle = {"origin": "rear-axle centre on the ground", "imu_in_vehicle": [float(value) for value in imu_translation]}
    if imu_note:
        vehicle["note"] = imu_note
    rig = Rig(sensors=sensors, vehicle=vehicle)
    rig.validate()
    return rig
