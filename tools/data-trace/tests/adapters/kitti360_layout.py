"""
A tiny KITTI-360 directory layout for the adapter's tests: synthetic values in KITTI-360's file formats, so the tests
need no dataset. The vehicle drives east through the Mercator origin, level, at 10 m/s; frame i is i metres east.
"""

from pathlib import Path

import numpy as np

SEQUENCE = "2013_05_28_drive_0000_sync"
FRAMES = 12
T0 = "2013-05-28 08:46:02"
POSE_FRAMES = range(2, FRAMES)
# The pose frame (x forward, y right, z down) of a level vehicle facing east, in the Mercator frame (x east, z up)
LEVEL_EAST = np.diag([1.0, -1.0, -1.0])
IMU_HEIGHT_MSL = 115.0

# Calibrations in KITTI-360's layout (rounded values of the real rig's geometry)
CAMERA_TO_POSE = {
    "image_00": [[0, 0, 1, 1.5], [1, 0, 0, 0.0], [0, 1, 0, -0.65]],
    "image_01": [[0, 0, 1, 1.5], [1, 0, 0, 0.6], [0, 1, 0, -0.65]],
    "image_02": [[1, 0, 0, 0.7], [0, 0, -1, -0.15], [0, 1, 0, -1.07]],
    "image_03": [[-1, 0, 0, 0.7], [0, 0, 1, 0.75], [0, 1, 0, -1.07]],
}
# Camera → Velodyne: optical axes onto x forward, y left, z up, the camera 0.8 m ahead of and 0.18 m below the Velodyne
CAMERA_TO_VELODYNE = [[0, 0, 1, 0.8], [-1, 0, 0, 0.0], [0, -1, 0, -0.18]]
SICK_TO_VELODYNE = [[1, 0, 0, -0.4], [0, 1, 0, 0.0], [0, 0, 1, -0.07]]


def timestamp(frame: int, offset_ms: int = 0) -> str:
    nanoseconds = frame * 100_000_000 + offset_ms * 1_000_000
    return f"{T0}.{nanoseconds:09d}" if nanoseconds < 1_000_000_000 else f"2013-05-28 08:46:{2 + nanoseconds // 1_000_000_000:02d}.{nanoseconds % 1_000_000_000:09d}"


def oxts_line(latitude: float, longitude: float) -> str:
    values = [latitude, longitude, IMU_HEIGHT_MSL] + [0.0] * 3 + [0.0, 10.0, 10.0] + [0.0] * 16
    return " ".join(repr(float(value)) for value in values) + " 4 10 4 4 4"


def _flat(matrix) -> str:
    return " ".join(f"{value:.10f}" for value in np.asarray(matrix, dtype=float).reshape(-1))


def write_ply(path: Path, positions: np.ndarray, semantic: np.ndarray):
    count = len(positions)
    header = (
        "ply\nformat binary_little_endian 1.0\ncomment author test\n"
        f"element vertex {count}\n"
        "property float x\nproperty float y\nproperty float z\n"
        "property uchar red\nproperty uchar green\nproperty uchar blue\n"
        "property int semantic\nproperty int instance\nproperty uchar visible\nproperty float confidence\nend_header\n")
    dtype = np.dtype([("x", "<f4"), ("y", "<f4"), ("z", "<f4"), ("red", "u1"), ("green", "u1"), ("blue", "u1"),
                      ("semantic", "<i4"), ("instance", "<i4"), ("visible", "u1"), ("confidence", "<f4")])
    points = np.zeros(count, dtype=dtype)
    points["x"], points["y"], points["z"] = positions.T
    points["red"] = 100
    points["semantic"] = semantic
    points["visible"] = 1
    points["confidence"] = 1.0
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header.encode("ascii") + points.tobytes())


def box_xml(index: int, label: str, kitti_id: int, instance: int, frame: int, dynamic: bool, transform) -> str:
    matrix = np.asarray(transform, dtype=float)
    return f"""<object{index}>
  <index>{index}</index>
  <label>{label}</label>
  <semanticId>{kitti_id}</semanticId>
  <instanceId>{instance}</instanceId>
  <timestamp>{frame if dynamic else -1}</timestamp>
  <dynamic>{int(dynamic)}</dynamic>
  <transform type_id="opencv-matrix"><rows>4</rows><cols>4</cols><dt>f</dt>
    <data>{_flat(matrix)}</data></transform>
  <start_frame>0</start_frame>
  <end_frame>{FRAMES - 1}</end_frame></object{index}>
"""


def write_layout(root: Path, mercator) -> Path:
    """
    Writes the layout under root and returns root. `mercator` is the adapter's MercatorFrame.
    """
    calibration = root / "calibration"
    calibration.mkdir(parents=True)
    (calibration / "calib_cam_to_pose.txt").write_text(
        "".join(f"{camera}: {_flat(matrix)}\n" for camera, matrix in CAMERA_TO_POSE.items()))
    (calibration / "calib_cam_to_velo.txt").write_text(_flat(CAMERA_TO_VELODYNE) + "\n")
    (calibration / "calib_sick_to_velo.txt").write_text(_flat(SICK_TO_VELODYNE) + "\n")
    (calibration / "perspective.txt").write_text("\n".join([
        "calib_time: 17-Feb-2016 14:23:48",
        "S_rect_00: 1408.000000 376.000000",
        "R_rect_00: 1 0 0 0 1 0 0 0 1",
        "P_rect_00: 552.5 0 682.0 0 0 552.5 238.7 0 0 0 1 0",
        "S_rect_01: 1408.000000 376.000000",
        "R_rect_01: 1 0 0 0 1 0 0 0 1",
        "P_rect_01: 552.5 0 682.0 -328.3 0 552.5 238.7 0 0 0 1 0",
    ]) + "\n")
    for camera in ("image_02", "image_03"):
        (calibration / f"{camera}.yaml").write_text(
            "%YAML:1.0\nmodel_type: MEI\ncamera_name: " + camera + "\nimage_width: 1400\nimage_height: 1400\n"
            "mirror_parameters:\n   xi: 2.2\ndistortion_parameters:\n   k1: 0.01\n   k2: 1.6\n   p1: 0.0004\n   p2: 0.0004\n"
            "projection_parameters:\n   gamma1: 1336.0\n   gamma2: 1335.0\n   u0: 717.0\n   v0: 705.0\n")

    # Frame i is i metres east of the origin
    latitudes, longitudes = mercator.to_latitude_longitude(np.arange(FRAMES, dtype=float), np.zeros(FRAMES))
    sync = root / "data_poses_oxts" / SEQUENCE / "oxts"
    (sync / "data").mkdir(parents=True)
    (sync / "timestamps.txt").write_text("".join(timestamp(frame) + "\n" for frame in range(FRAMES)))
    for frame in range(FRAMES):
        (sync / "data" / f"{frame:010d}.txt").write_text(oxts_line(latitudes[frame], longitudes[frame]))

    extract = root / "data_poses_oxts" / SEQUENCE.replace("_sync", "_extract") / "oxts"
    (extract / "data").mkdir(parents=True)
    count = FRAMES * 10
    lines = [f"{T0}.{index * 10_000_000:09d}" if index < 100 else f"2013-05-28 08:46:03.{(index - 100) * 10_000_000:09d}" for index in range(count)]
    lines[50] = lines[49]  # KITTI-360's logs have a few repeated timestamps
    (extract / "timestamps.txt").write_text("\n".join(lines) + "\n")
    for index in range(count):
        (extract / "data" / f"{index:010d}.txt").write_text(oxts_line(latitudes[0], longitudes[0]))

    velodyne = root / "data_3d_raw" / SEQUENCE / "velodyne_points"
    (velodyne / "data").mkdir(parents=True)
    (velodyne / "timestamps.txt").write_text("".join(timestamp(frame, 3) + "\n" for frame in range(FRAMES)))
    for frame in range(FRAMES):
        if frame == 5:
            continue  # a missing sweep
        points = np.array([[10.0, 0.0, -1.7, 0.5], [12.0, 1.0, -1.7, 0.25]], dtype=np.float32)
        points.tofile(velodyne / "data" / f"{frame:010d}.bin")

    poses = root / "data_poses" / SEQUENCE
    poses.mkdir(parents=True)
    rows = []
    for frame in POSE_FRAMES:
        transform = np.hstack([LEVEL_EAST, [[float(frame)], [0.0], [IMU_HEIGHT_MSL]]])
        rows.append(f"{frame} {_flat(transform)}")
    (poses / "poses.txt").write_text("\n".join(rows) + "\n")

    car_scale = np.diag([4.0, 2.0, 1.5])
    parked = np.eye(4)
    parked[:3, :3] = car_scale
    parked[:3, 3] = [20.0, 5.0, 115.0]
    objects = [box_xml(1, "car", 13, 1, -1, False, parked)]
    for frame in range(3, 6):
        moving = np.eye(4)
        moving[:3, :3] = car_scale
        moving[:3, 3] = [10.0 + frame, -2.0, 115.0]
        objects.append(box_xml(1 + frame, "car", 13, 2, frame, True, moving))
    boxes = root / "data_3d_bboxes" / "train"
    boxes.mkdir(parents=True)
    (boxes / f"{SEQUENCE}.xml").write_text('<?xml version="1.0"?>\n<opencv_storage>\n' + "".join(objects) + "</opencv_storage>\n")

    # A road patch and a wall across a tile border (x = 25.6 m from the origin), with duplicates closer than 2 cm
    grid = np.stack(np.meshgrid(np.arange(20.0, 31.0, 0.5), np.arange(-3.0, 3.0, 0.5)), axis=-1).reshape(-1, 2)
    road = np.column_stack([grid, np.full(len(grid), IMU_HEIGHT_MSL - 0.9)])
    wall = np.column_stack([np.full(40, 28.0), np.repeat(np.arange(-2.0, 2.0, 0.5), 5), np.tile(np.arange(0.0, 2.5, 0.5), 8) + 114.1])
    duplicates = road[:10] + 0.001
    positions = np.concatenate([road, wall, duplicates])
    semantic = np.concatenate([np.full(len(road), 7), np.full(len(wall), 12), np.full(len(duplicates), 7)])
    write_ply(root / "data_3d_semantics" / "train" / SEQUENCE / "static" / f"0000000000_{FRAMES - 1:010d}.ply", positions, semantic)
    return root
