import struct

import numpy as np
import pytest

from data_trace.exceptions import ConfigurationError, PackFormatError
from data_trace.formats.format_boxes import BoxFile, BoxFrame, BoxInstance, BoxObject, BoxPose, read_box_file, write_box_file
from data_trace.formats.format_pack import (
    BLOB_HEADER_SIZE, BlobWriter, LidarChannel, LidarSweep, StreamContent, find_type_declaration, record_fields,
    write_pack_file)
from data_trace.formats.pack_reader import BlobReader, read_pack_file
from data_trace.pack.data_type import DataType
from data_trace.types.type_ins import INS_DOUBLE_FIELDS, INS_INTEGER_FIELDS
from data_trace.types.type_pose import SIGMA_FIELDS, TRANSFORM_FIELDS

T0 = 1369730762491409588


def record_size(type_name: str) -> int:
    return sum(field.size for field in record_fields(find_type_declaration(type_name)))


@pytest.mark.parametrize("type_name, size", [
    ("frame", 9), ("pose", 129), ("ins", 228), ("camera_index", 20), ("camera_index_exposure", 28), ("lidar_index", 20)])
def test_record_sizes_are_those_of_the_design(type_name, size):
    assert record_size(type_name) == size


def make_records(type_name: str, count: int) -> list[dict]:
    fields = find_type_declaration(type_name).fields
    records = []
    for index in range(count):
        record = {"timestamp_ns": T0 + index * 1_000_000}
        for number, field in enumerate(fields):
            if field.data_type in (DataType.FLOAT, DataType.DOUBLE):
                # Exact in f32 as well as f64
                record[field.name] = index + number / 8
            else:
                record[field.name] = (index + number) % 2 if field.name == "has_pose" else (index * 3 + number) % 256
        records.append(record)
    return records


@pytest.mark.parametrize("type_name", ["frame", "pose", "ins", "camera_index", "camera_index_exposure", "lidar_index"])
def test_every_stream_type_round_trips(tmp_path, type_name):
    # Enough records for several pages
    records = make_records(type_name, count=150)
    type_declaration = find_type_declaration(type_name)
    path = tmp_path / f"{type_name}.avs"
    write_pack_file(path, [StreamContent(name=type_name, type_declaration=type_declaration, records=records)], page_size=1024)

    pack = read_pack_file(path)
    assert len(pack.streams) == 1
    stream = pack.streams[0]
    assert stream.matches(type_declaration)
    assert stream.as_dicts(type_declaration) == records
    assert pack.page_count > 1


def test_pose_and_ins_keep_their_field_order_and_types():
    pose = find_type_declaration("pose").fields
    assert [field.name for field in pose] == TRANSFORM_FIELDS + ["quality"] + SIGMA_FIELDS
    assert [field.data_type for field in pose] == [DataType.DOUBLE] * 12 + [DataType.UNSIGNED_INT_8] + [DataType.FLOAT] * 6
    ins = find_type_declaration("ins").fields
    assert [field.name for field in ins] == INS_DOUBLE_FIELDS + INS_INTEGER_FIELDS
    assert [field.data_type for field in ins] == [DataType.DOUBLE] * 25 + [DataType.INT_32] * 5


def test_a_stream_of_another_type_does_not_match(tmp_path):
    path = tmp_path / "index.avs"
    write_pack_file(path, [StreamContent("a", find_type_declaration("camera_index"), make_records("camera_index", 2))])
    stream = read_pack_file(path).streams[0]
    assert stream.matches(find_type_declaration("lidar_index"))  # the same layout: a reader can't tell them apart
    assert not stream.matches(find_type_declaration("camera_index_exposure"))
    with pytest.raises(PackFormatError):
        stream.as_dicts(find_type_declaration("frame"))


def test_a_value_out_of_range_is_rejected(tmp_path):
    records = make_records("frame", 1)
    records[0]["has_pose"] = 256
    with pytest.raises(ConfigurationError, match="out of its field's range"):
        write_pack_file(tmp_path / "frames.avs", [StreamContent("frames", find_type_declaration("frame"), records)])
    assert not (tmp_path / "frames.avs").exists()


def test_blob_file_header_and_payloads(tmp_path):
    path = tmp_path / "image.avd"
    payloads = [b"\x89PNG first", b"", b"third payload"]
    with BlobWriter(path) as blob:
        locations = [blob.append(payload) for payload in payloads]

    data = path.read_bytes()
    assert data[:4] == b"AVBL"
    assert struct.unpack_from("<IQ", data, 4) == (1, 3)
    assert locations[0] == (BLOB_HEADER_SIZE, len(payloads[0]))
    reader = BlobReader(path)
    assert reader.payload_count == 3
    assert [reader.read(offset, size) for offset, size in locations] == payloads
    with pytest.raises(PackFormatError):
        reader.read(len(data) - 2, 4)


def make_sweep(point_count: int, channels: LidarChannel) -> LidarSweep:
    positions = np.arange(point_count * 3, dtype=np.float32).reshape(point_count, 3) / 4
    return LidarSweep(
        positions=positions,
        intensity=np.linspace(0, 1, point_count, dtype=np.float32) if channels & LidarChannel.intensity else None,
        ring=(np.arange(point_count) % 64).astype(np.uint8) if channels & LidarChannel.ring else None,
        time_offset=(np.arange(point_count, dtype=np.int32) * -1000) if channels & LidarChannel.time_offset else None)


@pytest.mark.parametrize("channels", [LidarChannel(0), LidarChannel.intensity, LidarChannel.ring | LidarChannel.time_offset, LidarChannel(7)])
def test_lidar_sweeps_round_trip_with_and_without_channels(channels):
    sweep = make_sweep(point_count=37, channels=channels)
    payload = sweep.encode()
    assert struct.unpack_from("<IB", payload) == (37, int(channels))

    decoded = LidarSweep.decode(payload)
    assert decoded.channels == channels
    np.testing.assert_array_equal(decoded.positions, sweep.positions)
    for channel in LidarChannel:
        expected = getattr(sweep, channel.name)
        if expected is None:
            assert getattr(decoded, channel.name) is None
        else:
            np.testing.assert_array_equal(getattr(decoded, channel.name), expected)


def test_lidar_channel_blocks_follow_the_positions_in_bit_order():
    sweep = make_sweep(point_count=2, channels=LidarChannel(7))
    payload = sweep.encode()
    offset = 5 + 2 * 12
    assert payload[5:offset] == sweep.positions.tobytes()
    assert payload[offset:offset + 8] == sweep.intensity.tobytes()
    assert payload[offset + 8:offset + 10] == sweep.ring.tobytes()
    assert payload[offset + 10:] == sweep.time_offset.tobytes()


def test_an_empty_sweep_and_bad_sweeps():
    assert LidarSweep.decode(LidarSweep(positions=np.zeros((0, 3), np.float32)).encode()).point_count == 0
    payload = make_sweep(4, LidarChannel.intensity).encode()
    with pytest.raises(PackFormatError):
        LidarSweep.decode(payload[:-1])
    with pytest.raises(PackFormatError):
        LidarSweep.decode(payload[:4] + b"\x08" + payload[5:])
    with pytest.raises(ConfigurationError):
        LidarSweep(positions=np.zeros((2, 3)), ring=np.array([0, 300])).encode()
    with pytest.raises(ConfigurationError):
        LidarSweep(positions=np.zeros((2, 3)), intensity=np.zeros(3)).encode()


def test_boxes_round_trip_with_corners(tmp_path):
    quarter_turn = (0.7071067811865476, 0.0, 0.0, 0.7071067811865476)
    parked = BoxObject(1, 40, 26, 26001, BoxPose((10.0, 2.0, 0.5), (4.0, 2.0, 1.0), quarter_turn))
    moving = BoxObject(5, 41, 27, 27001, BoxPose((0.0, 0.0, 1.0), (8.0, 2.5, 3.0), (1.0, 0.0, 0.0, 0.0)), dynamic=True)
    frames = [BoxFrame(T0 + index, (BoxInstance(5, BoxPose((float(index), 0.0, 1.0), (8.0, 2.5, 3.0), (1.0, 0.0, 0.0, 0.0))),))
              for index in range(3)] + [BoxFrame(T0 + 10)]
    path = tmp_path / "boxes.avb"
    write_box_file(path, BoxFile(objects=[moving, parked], frames=frames))

    read = read_box_file(path)
    assert [box.object_id for box in read.objects] == [1, 5]
    assert read.objects[1].dynamic and not read.objects[0].dynamic
    assert read.objects[0].class_id == 40 and read.objects[0].semantic_id == 26 and read.objects[0].instance_id == 26001
    assert [frame.timestamp_ns for frame in read.frames] == [frame.timestamp_ns for frame in frames]
    assert [len(frame.instances) for frame in read.frames] == [1, 1, 1, 0]
    assert read.frames[2].instances[0].pose.center == (2.0, 0.0, 1.0)

    # Corner 0 is (−x, −y, −z) in the box frame; turned by 90° about z, box x points north
    corners = np.frombuffer(path.read_bytes(), dtype="<f8", count=24, offset=24 + 64).reshape(8, 3)
    np.testing.assert_allclose(corners[0], [10.0 + 1.0, 2.0 - 2.0, 0.0], atol=1e-12)
    np.testing.assert_allclose(corners[7], [10.0 - 1.0, 2.0 + 2.0, 1.0], atol=1e-12)
    assert len(path.read_bytes()) == 24 + 2 * 256 + 4 * 16 + 3 * 56


def test_boxes_reject_instances_of_static_objects(tmp_path):
    parked = BoxObject(1, 40, 26, 26001, BoxPose((0.0, 0.0, 0.0), (1.0, 1.0, 1.0), (1.0, 0.0, 0.0, 0.0)))
    frame = BoxFrame(T0, (BoxInstance(1, parked.pose),))
    with pytest.raises(ConfigurationError):
        write_box_file(tmp_path / "boxes.avb", BoxFile(objects=[parked], frames=[frame]))
    with pytest.raises(ConfigurationError):
        write_box_file(tmp_path / "boxes.avb", BoxFile(objects=[BoxObject(1, 40, 26, 1, BoxPose((0, 0, 0), (1, 1, 1), (2.0, 0, 0, 0)))]))
