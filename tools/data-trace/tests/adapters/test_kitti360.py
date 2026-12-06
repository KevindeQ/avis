import json
import os
from pathlib import Path
import sys

import numpy as np
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import kitti360_layout as layout  # noqa: E402

from data_trace.adapters.kitti360.adapter import (  # noqa: E402
    FrameConverter, Kitti360Adapter, Kitti360Options, load_configuration, read_ply)
from data_trace.adapters.kitti360.calibration import build_rig, read_named_transforms, read_transform  # noqa: E402
from data_trace.adapters.kitti360.labels import BY_KITTI_ID, LABELS  # noqa: E402
from data_trace.canonical.manifest import load_manifest, verify_sequence_pack  # noqa: E402
from data_trace.canonical.rig import load_rig  # noqa: E402
from data_trace.formats.format_boxes import read_box_file  # noqa: E402
from data_trace.formats.format_pack import find_type_declaration  # noqa: E402
from data_trace.formats.format_point_tiles import read_point_tile, read_point_tile_index  # noqa: E402
from data_trace.formats.pack_reader import read_pack_file  # noqa: E402
from data_trace.geo import MercatorFrame, decimal_year, matrix_to_quaternion, to_ecef, to_geodetic  # noqa: E402
from data_trace.ingest.ingest_command import ingest  # noqa: E402
from data_trace.pack.timestamps import parse_timestamp_ns  # noqa: E402

REPOSITORY_ROOT = Path(__file__).resolve().parents[4]
GOLDEN_VECTORS = REPOSITORY_ROOT / "tests" / "data" / "geo" / "golden_vectors.json"
KITTI360_ROOT = Path(os.environ.get("KITTI360_ROOT", "D:/Data/KITTI-360"))
KITTI360_SEQUENCE = "2013_05_28_drive_0000_sync"
needs_kitti360 = pytest.mark.skipif(
    not (KITTI360_ROOT / "calibration" / "calib_cam_to_pose.txt").is_file(),
    reason=f"KITTI-360 isn't at {KITTI360_ROOT} (set KITTI360_ROOT)")


@pytest.fixture(scope="module")
def configuration():
    return load_configuration()


def records(directory: Path, name: str, type_name: str) -> list[dict]:
    return read_pack_file(directory / f"{name}.avs").streams[0].as_dicts(find_type_declaration(type_name))


# --- geo ---

def test_geodetic_and_ecef_match_the_golden_vectors():
    vectors = json.loads(GOLDEN_VECTORS.read_text(encoding="utf-8"))
    tolerances = vectors["tolerances"]
    cases = vectors["geodetic_ecef"]["vectors"]
    assert cases
    for case in cases:
        geodetic = case["geodetic"]
        latitude, longitude, height = geodetic["latitude_deg"], geodetic["longitude_deg"], geodetic["height_m"]
        np.testing.assert_allclose(to_ecef(latitude, longitude, height), case["ecef"], rtol=0, atol=tolerances["ecef_m"])
        back_latitude, back_longitude, back_height = to_geodetic(np.asarray(case["ecef"]))
        assert back_height == pytest.approx(height, abs=tolerances["height_m"])
        assert back_latitude == pytest.approx(latitude, abs=tolerances["latitude_longitude_deg"])
        if abs(latitude) < 90:
            assert (back_longitude - longitude + 180) % 360 - 180 == pytest.approx(0, abs=tolerances["latitude_longitude_deg"])


def test_the_mercator_frame_round_trips_and_has_its_origin_at_zero(configuration):
    mercator = configuration.mercator
    x, y = mercator.from_latitude_longitude(mercator.origin_latitude_deg, mercator.origin_longitude_deg)
    assert abs(x) < 1e-9 and abs(y) < 1e-9
    latitude, longitude = mercator.to_latitude_longitude(966.49, 3784.74)
    np.testing.assert_allclose(mercator.from_latitude_longitude(latitude, longitude), (966.49, 3784.74), atol=1e-8)
    # The Mercator origin at mean sea level is the local frame's origin less the geoid undulation
    converter = FrameConverter(configuration)
    origin = converter.points(np.array([0.0, 0.0, -configuration.geoid_undulation_m]))
    np.testing.assert_allclose(origin, [0.0, 0.0, 0.0], atol=1e-6)
    # Mercator's metre east is 1.0019 m of the ground at 49°N: a sphere of radius a against the ellipsoid's wider
    # prime vertical; the Jacobian carries it, and a transform's origin is the point conversion
    jacobian = converter.jacobian(np.zeros(3))
    assert jacobian[0, 0] == pytest.approx(1.0019, abs=1e-4)
    assert jacobian[2, 2] == pytest.approx(1.0, abs=1e-6)
    pose = np.eye(4)
    pose[:3, 3] = [500.0, -300.0, 115.0]
    moved = converter.transform(pose)
    np.testing.assert_allclose(moved[:3, 3], converter.points(pose[:3, 3]), atol=1e-9)
    np.testing.assert_allclose(moved[:3, :3] @ moved[:3, :3].T, np.eye(3), atol=1e-12)


def test_quaternions_and_epochs():
    assert matrix_to_quaternion(np.eye(3)) == (1.0, 0.0, 0.0, 0.0)
    w, x, y, z = matrix_to_quaternion(np.diag([1.0, -1.0, -1.0]))
    assert (abs(w), abs(x), abs(y), abs(z)) == pytest.approx((0.0, 1.0, 0.0, 0.0))
    assert decimal_year(parse_timestamp_ns("2013-05-28 08:46:02")) == pytest.approx(2013.4037, abs=1e-4)


# --- labels and configuration ---

def test_the_class_mapping_covers_every_kitti360_label(configuration):
    assert {label.name for label in LABELS} == set(configuration.class_mapping)
    table = configuration.class_of_label_id()
    assert table[7] == configuration.class_ids["road"]
    assert table[6] == configuration.class_ids["terrain"]
    assert table[26] == configuration.class_ids["car"]
    assert BY_KITTI_ID[13].name == "car" and BY_KITTI_ID[11].name == "building"


# --- the adapter on the synthetic layout ---

@pytest.fixture(scope="module")
def source(tmp_path_factory, configuration) -> Path:
    return layout.write_layout(tmp_path_factory.mktemp("kitti360"), configuration.mercator)


@pytest.fixture(scope="module")
def pack(source, tmp_path_factory) -> Path:
    output = tmp_path_factory.mktemp("packs")
    Kitti360Adapter(Kitti360Options(source=source, sequence=layout.SEQUENCE, output=output)).run()
    return output / layout.SEQUENCE


def test_the_manifest_declares_the_provided_products(pack):
    manifest = load_manifest(pack)
    assert set(manifest["products"]) == {"poses", "boxes", "fused_points", "labels"}
    assert manifest["frames"] == {"first": 0, "last": layout.FRAMES - 1, "source": "oxts_sync"}
    assert manifest["geo_frame"]["kind"] == "local_enu"
    assert manifest["geo_frame"]["converted_from"]["kind"] == "kitti360_mercator"
    assert manifest["epoch"] == 2013.4 and manifest["split"] == "train"
    assert manifest["streams"]["velodyne"]["channels"] == ["intensity"]
    assert verify_sequence_pack(pack) == []


def test_the_frames_say_which_have_poses(pack):
    frames = records(pack, "frames", "frame")
    assert [frame["has_pose"] for frame in frames] == [int(frame in layout.POSE_FRAMES) for frame in range(layout.FRAMES)]
    assert frames[0]["timestamp_ns"] == parse_timestamp_ns(layout.timestamp(0))


def test_poses_are_vehicle_to_local_enu(pack, configuration):
    poses = records(pack, "poses", "pose")
    assert len(poses) == len(layout.POSE_FRAMES)
    for frame, pose in zip(layout.POSE_FRAMES, poses):
        transform = np.array([[pose[f"transform_{row}{column}"] for column in range(4)] for row in range(3)])
        # Level and facing east: the vehicle's axes are the frame's
        # (the east axis turns by about 1e-7 rad per metre east of the origin)
        np.testing.assert_allclose(transform[:, :3], np.eye(3), atol=1e-5)
        # Frame i is i metres east (the IMU); the vehicle origin is the IMU's position in the vehicle frame away from it
        imu_height = layout.IMU_HEIGHT_MSL + configuration.geoid_undulation_m
        imu = configuration.local_frame.from_geodetic(*configuration.mercator.to_latitude_longitude(float(frame), 0.0), imu_height)
        local = imu - transform[:, :3] @ np.array(configuration.imu_translation)
        np.testing.assert_allclose(transform[:, 3], local, atol=1e-6)
        assert pose["quality"] == 1 and np.isnan(pose["sigma_x"])


def test_ins_keeps_its_own_timestamps_and_drops_repeats(pack):
    ins = records(pack, "ins", "ins")
    timestamps = [record["timestamp_ns"] for record in ins]
    assert timestamps == sorted(set(timestamps))
    assert len(ins) == layout.FRAMES * 10 - 1
    assert ins[0]["velocity_east"] == 10.0 and ins[0]["number_of_satellites"] == 10


def test_velodyne_sweeps_keep_their_timestamps_and_skip_missing_files(pack):
    sweeps = records(pack, "velodyne", "lidar_index")
    assert len(sweeps) == layout.FRAMES - 1
    assert sweeps[0]["timestamp_ns"] == parse_timestamp_ns(layout.timestamp(0, 3))


def test_the_rig_chains_the_calibration(pack, configuration):
    rig = load_rig(pack / "rig.yaml")
    assert {sensor.id for sensor in rig.sensors} == {"oxts", "velodyne", "sick", "image_00", "image_01", "image_02", "image_03"}
    assert rig.sensor("velodyne").stream == "velodyne" and rig.sensor("image_00").stream is None
    imu = np.array(configuration.imu_translation)
    # The camera is 1.5 m ahead of and 0.65 m above the IMU, looking forward
    camera = rig.sensor("image_00").extrinsics.matrix()
    np.testing.assert_allclose(camera[:3, 3], imu + [1.5, 0.0, 0.65], atol=1e-9)
    np.testing.assert_allclose(camera[:3, :3], np.eye(3), atol=1e-9)
    # The Velodyne: the camera is 0.8 m ahead of and 0.18 m below it
    velodyne = rig.sensor("velodyne").extrinsics.matrix()
    np.testing.assert_allclose(velodyne[:3, 3], imu + [0.7, 0.0, 0.83], atol=1e-9)
    np.testing.assert_allclose(velodyne[:3, :3], np.eye(3), atol=1e-9)
    # image_01 is 0.6 m to the right; image_02 looks left
    np.testing.assert_allclose(rig.sensor("image_01").extrinsics.matrix()[:3, 3], imu + [1.5, -0.6, 0.65], atol=1e-9)
    np.testing.assert_allclose(rig.sensor("image_02").extrinsics.matrix()[:3, 0], [0.0, 1.0, 0.0], atol=1e-9)
    assert rig.sensor("image_02").model == "mei" and rig.sensor("image_02").intrinsics["xi"] == 2.2
    assert rig.sensor("image_00").intrinsics["fx"] == 552.5


def test_boxes_are_converted_and_tracked(pack, configuration):
    boxes = read_box_file(pack / "boxes.avb")
    car = configuration.class_ids["car"]
    assert [(box.object_id, box.dynamic, box.class_id, box.semantic_id) for box in boxes.objects] == [(26001, False, car, 26), (26002, True, car, 26)]
    parked = boxes.objects[0].pose
    # Sizes go through the Mercator Jacobian: 0.19 % longer east-west, 0.1 % shorter north-south at 49°N
    jacobian = FrameConverter(configuration).jacobian(np.array([20.0, 5.0, 115.0]))
    np.testing.assert_allclose(parked.extent, (4.0 * jacobian[0, 0], 2.0 * jacobian[1, 1], 1.5), rtol=1e-6)
    np.testing.assert_allclose(parked.rotation, (1.0, 0.0, 0.0, 0.0), atol=1e-5)  # the east axis turns 20 m east
    np.testing.assert_allclose(parked.center, FrameConverter(configuration).points(np.array([20.0, 5.0, 115.0])), atol=1e-9)
    assert [len(frame.instances) for frame in boxes.frames] == [1 if frame in (3, 4, 5) else 0 for frame in range(layout.FRAMES)]


def test_fused_points_are_tiled_deduplicated_and_labelled(source, pack, configuration):
    _, entries = read_point_tile_index(pack / "pointcloud" / "tiles.avt")
    assert len(entries) >= 2  # the patch crosses x = 25.6 m
    ply = read_ply(next((source / "data_3d_semantics").rglob("*.ply")))
    total = sum(entry.point_count for entry in entries)
    assert len(ply) - 10 <= total < len(ply)
    labels = np.concatenate([read_point_tile(pack / "pointcloud" / entry.file_name)[2] for entry in entries])
    assert set(labels) == {configuration.class_ids["road"], configuration.class_ids["wall"]}
    positions, _, tile_labels, normals = read_point_tile(pack / "pointcloud" / entries[0].file_name)
    road = tile_labels == configuration.class_ids["road"]
    assert np.all(normals[road][:, 2] > 0.99)


def test_products_none_declares_nothing(source, tmp_path):
    ingest({"avis_ingest": 1, "adapter": "kitti360", "source": str(source), "sequence": layout.SEQUENCE,
            "output": str(tmp_path), "products": "none"})
    pack = tmp_path / layout.SEQUENCE
    manifest = load_manifest(pack)
    assert manifest["products"] == {}
    assert "poses" not in manifest["streams"] and "boxes" not in manifest and "pointcloud" not in manifest
    assert {frame["has_pose"] for frame in records(pack, "frames", "frame")} == {0}
    assert set(manifest["streams"]) == {"frames", "ins", "velodyne"}


def test_a_window_and_a_second_run(source, tmp_path):
    options = Kitti360Options(source=source, sequence=layout.SEQUENCE, output=tmp_path, first_frame=3, last_frame=6, fused_points=False)
    Kitti360Adapter(options).run()
    manifest = load_manifest(tmp_path / layout.SEQUENCE)
    assert manifest["frames"]["first"] == 3 and manifest["frames"]["last"] == 6
    assert manifest["streams"]["poses"]["records"] == 4 and manifest["streams"]["velodyne"]["records"] == 3
    again = Kitti360Adapter(options).run()
    assert set(again.results.values()) == {"unchanged"}


# --- on KITTI-360 itself (skipped without the data) ---

@needs_kitti360
def test_the_velodyne_extrinsic_is_the_hand_computed_chain(configuration):
    calibration = KITTI360_ROOT / "calibration"
    rig = build_rig(calibration, configuration.imu_translation, {})
    camera_to_pose = read_named_transforms(calibration / "calib_cam_to_pose.txt")["image_00"]
    camera_to_velodyne = read_transform(calibration / "calib_cam_to_velo.txt")
    pose_to_vehicle = np.diag([1.0, -1.0, -1.0, 1.0])
    pose_to_vehicle[:3, 3] = configuration.imu_translation
    expected = pose_to_vehicle @ camera_to_pose @ np.linalg.inv(camera_to_velodyne)
    np.testing.assert_allclose(rig.sensor("velodyne").extrinsics.matrix(), expected, atol=1e-9)
    # Its height above the ground: 1.75 m in the sweeps; on the car's centre line, like the camera pairs' centres
    assert rig.sensor("velodyne").extrinsics.translation[2] == pytest.approx(1.75, abs=0.02)
    assert rig.sensor("velodyne").extrinsics.translation[1] == pytest.approx(0.0, abs=0.01)
    for left, right in (("image_00", "image_01"), ("image_02", "image_03")):
        centre = 0.5 * (rig.sensor(left).extrinsics.translation[1] + rig.sensor(right).extrinsics.translation[1])
        assert centre == pytest.approx(0.0, abs=0.01)


@needs_kitti360
def test_every_kitti360_label_in_the_boxes_is_known():
    import xml.etree.ElementTree as ElementTree
    root = ElementTree.parse(KITTI360_ROOT / "data_3d_bboxes" / "train" / f"{KITTI360_SEQUENCE}.xml").getroot()
    assert {int(element.findtext("semanticId")) for element in root} <= set(BY_KITTI_ID)


@needs_kitti360
@pytest.mark.skipif(not (KITTI360_ROOT / "data_poses" / KITTI360_SEQUENCE / "poses.txt").is_file(),
                    reason="KITTI-360's data_poses isn't there")
def test_a_known_pose_lies_on_the_street(configuration, tmp_path):
    # Frame 99's OXTS position (data_poses_oxts, …_sync/oxts/data/0000000099.txt): the provided pose of the same frame
    # lies within a metre of it, since the vehicle origin is taken to be below the IMU. (poses.txt skips frames
    # where the vehicle barely moved, frame 100 among them.)
    Kitti360Adapter(Kitti360Options(source=KITTI360_ROOT, sequence=KITTI360_SEQUENCE, output=tmp_path, first_frame=99,
                                    last_frame=99, fused_points=False, sick=False, cameras=[])).run()
    pose = records(tmp_path / KITTI360_SEQUENCE, "poses", "pose")[0]
    latitude, longitude, _ = configuration.local_frame.to_geodetic(np.array([pose["transform_03"], pose["transform_13"], pose["transform_23"]]))
    reference = (49.017849512172, 8.4411451434842)
    north = (latitude - reference[0]) * 111_200
    east = (longitude - reference[1]) * 111_200 * np.cos(np.radians(reference[0]))
    assert np.hypot(north, east) < 1.0
