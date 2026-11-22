import os
from pathlib import Path
import shutil
import sys

import numpy as np
import pytest
import yaml

from data_trace.canonical.manifest import Product, SequenceMetadata, content_hash, file_hash, load_manifest, verify_sequence_pack
from data_trace.canonical.sequence_pack import CameraImage, SequencePackWriter
from data_trace.exceptions import ConfigurationError, PackFormatError
from data_trace.formats.format_boxes import read_box_file
from data_trace.formats.format_pack import LidarSweep, find_type_declaration
from data_trace.formats.pack_reader import BlobReader, read_pack_file
from data_trace.testing import straight_drive
from data_trace.testing.straight_drive import SEQUENCE, write_straight_drive

REPOSITORY_ROOT = Path(__file__).resolve().parents[4]
CHECKED_IN_FIXTURE = REPOSITORY_ROOT / "tests" / "data" / "dataset" / SEQUENCE
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))

import make_sequence_fixture  # noqa: E402


@pytest.fixture(scope="module")
def pack(tmp_path_factory) -> Path:
    root = tmp_path_factory.mktemp("packs")
    write_straight_drive(root)
    return root / SEQUENCE


def stream_dicts(directory: Path, name: str, type_name: str) -> list[dict]:
    return read_pack_file(directory / f"{name}.avs").streams[0].as_dicts(find_type_declaration(type_name))


def test_the_manifest_has_the_fields_of_the_design(pack):
    manifest = load_manifest(pack)
    assert list(manifest) == [
        "avis_pack", "dataset", "sequence", "source_version", "packer_version", "adapter", "time_base_ns", "epoch",
        "geo_frame", "frames", "split", "products", "rig", "streams", "boxes", "content_hash"]
    assert manifest["products"]["poses"] == {"source": "synthetic", "caveats": ["a straight line at constant speed"]}
    assert manifest["time_base_ns"] == straight_drive.TIME_BASE_NS
    assert manifest["frames"] == {"first": 0, "last": 19}
    assert manifest["streams"]["velodyne"]["channels"] == ["intensity", "ring", "time_offset"]
    assert manifest["streams"]["image_00"]["blob"] == "image_00.avd"
    assert {name: stream["records"] for name, stream in manifest["streams"].items()} == {
        "frames": 20, "poses": 19, "ins": 191, "image_00": 20, "velodyne": 20}
    assert manifest["boxes"]["objects"] == 2


def test_the_hashes_verify_and_a_changed_byte_does_not(pack, tmp_path):
    assert verify_sequence_pack(pack) == []

    copy = tmp_path / SEQUENCE
    shutil.copytree(pack, copy)
    data = bytearray((copy / "velodyne.avd").read_bytes())
    data[100] ^= 1
    (copy / "velodyne.avd").write_bytes(bytes(data))
    assert [problem.split(":")[0] for problem in verify_sequence_pack(copy)] == ["velodyne.avd"]


def test_the_content_hash_is_over_the_sorted_file_hashes(pack):
    manifest = load_manifest(pack)
    hashes = [file_hash(path) for path in sorted(pack.iterdir()) if path.name != "manifest.yaml"]
    assert manifest["content_hash"] == content_hash(reversed(hashes))


def test_every_stream_reads_back(pack):
    frames = stream_dicts(pack, "frames", "frame")
    assert [frame["has_pose"] for frame in frames] == [0 if index == 7 else 1 for index in range(20)]
    assert frames[0]["timestamp_ns"] == load_manifest(pack)["time_base_ns"]

    poses = stream_dicts(pack, "poses", "pose")
    assert [pose["transform_03"] for pose in poses] == [float(index) for index in range(20) if index != 7]

    ins = stream_dicts(pack, "ins", "ins")
    assert ins[0]["velocity_east"] == 10.0 and ins[0]["number_of_satellites"] == 10

    images = stream_dicts(pack, "image_00", "camera_index_exposure")
    blob = BlobReader(pack / "image_00.avd")
    assert blob.payload_count == 20
    payloads = list(blob.payloads(images))
    assert all(payload.startswith(b"\x89PNG\r\n\x1a\n") for payload in payloads)
    assert payloads[3] == straight_drive.camera_images()[3].data
    assert images[5]["exposure_us"] == 2005.0

    sweeps = stream_dicts(pack, "velodyne", "lidar_index")
    sweep = LidarSweep.decode(BlobReader(pack / "velodyne.avd").read(sweeps[4]["offset"], sweeps[4]["size"]))
    assert sweep.point_count == 64
    assert sweep.positions[0, 0] == 21.0
    assert list(sweep.ring[::16]) == [0, 1, 2, 3]
    assert sweep.time_offset[15] == 15 * 6_250_000

    boxes = read_box_file(pack / "boxes.avb")
    assert [box.dynamic for box in boxes.objects] == [False, True]
    assert len(boxes.frames) == 20


def test_packing_twice_skips_unchanged_files(tmp_path):
    first = write_straight_drive(tmp_path)
    assert set(first.results.values()) == {"written"}
    times = {path.name: path.stat().st_mtime_ns for path in first.directory.iterdir()}

    second = write_straight_drive(tmp_path)
    assert set(second.results.values()) == {"unchanged"}
    assert {path.name: path.stat().st_mtime_ns for path in second.directory.iterdir()} == times
    assert not any(path.name.endswith(".partial") for path in second.directory.iterdir())


def test_a_changed_file_is_written_again(tmp_path):
    writer = write_straight_drive(tmp_path)
    (writer.directory / "ins.avs").write_bytes(b"stale")
    again = write_straight_drive(tmp_path)
    assert {name for name, result in again.results.items() if result == "written"} == {"ins.avs"}
    assert verify_sequence_pack(again.directory) == []


def test_the_checked_in_fixture_is_what_the_generator_writes(pack):
    assert verify_sequence_pack(CHECKED_IN_FIXTURE) == []
    assert make_sequence_fixture.differences(expected=CHECKED_IN_FIXTURE, actual=pack) == []


def metadata(**changes) -> SequenceMetadata:
    values = dict(dataset="test", sequence="s", source_version="1", adapter_name="test", adapter_version="0",
                  epoch=2020.0, geo_frame={"kind": "local_enu"}, split="none", products={})
    values.update(changes)
    return SequenceMetadata(**values)


def test_a_stream_without_frames_takes_its_first_timestamp_as_time_base(tmp_path):
    writer = SequencePackWriter(tmp_path / "s")
    writer.write_lidar_stream("lidar", [(500, LidarSweep(positions=np.zeros((1, 3), np.float32)))])
    writer.write_camera_stream("camera", [CameraImage(400, b"jpeg"), CameraImage(450, b"jpeg2")])
    manifest = writer.finish(metadata())
    assert manifest["time_base_ns"] == 400
    assert "frames" not in manifest
    assert manifest["streams"]["lidar"]["channels"] == []
    assert read_pack_file(tmp_path / "s" / "camera.avs").streams[0].matches(find_type_declaration("camera_index"))


@pytest.mark.parametrize("write", [
    lambda writer: writer.write_lidar_stream("lidar", [
        (1, LidarSweep(positions=np.zeros((1, 3)), intensity=np.zeros(1))), (2, LidarSweep(positions=np.zeros((1, 3))))]),
    lambda writer: writer.write_camera_stream("camera", [CameraImage(1, b"a", 1.0, 1.0), CameraImage(2, b"b")]),
    lambda writer: writer.write_camera_stream("camera", [CameraImage(2, b"a"), CameraImage(1, b"b")]),
    lambda writer: writer.write_camera_stream("../camera", [CameraImage(1, b"a")]),
])
def test_invalid_streams_are_rejected_and_leave_nothing_behind(tmp_path, write):
    writer = SequencePackWriter(tmp_path / "s")
    with pytest.raises(Exception) as error:
        write(writer)
    assert isinstance(error.value, (ConfigurationError, PackFormatError)) or "timestamps" in str(error.value)
    assert not any((tmp_path / "s").iterdir()) if (tmp_path / "s").exists() else True


@pytest.mark.parametrize("changes", [
    {"split": "validation"}, {"products": {"poses": Product("x")}}, {"products": {"dragons": Product("x")}},
    {"products": {"fused_points": Product("x")}}, {"geo_frame": {}}])
def test_invalid_metadata_is_rejected(tmp_path, changes):
    writer = SequencePackWriter(tmp_path / "s")
    writer.write_camera_stream("camera", [CameraImage(1, b"a")])
    with pytest.raises(PackFormatError):
        writer.finish(metadata(**changes))
    assert not (tmp_path / "s" / "manifest.yaml").exists()
