import struct
from pathlib import Path

import pytest

from data_trace.exceptions import ConfigurationError, TimestampError
from data_trace.formats.format_pack import PackFormat
from data_trace.formats.property_bag import PropertyBag
from data_trace.pack.data_collector import DataCollector
from data_trace.pack.data_stream_definition import DataStreamDefinition
from data_trace.pack.data_type import DataType
from data_trace.pack.pack_definition import PackDefinition

NO_PAGE = 0xFFFFFFFF
STRUCT_CODES = {DataType.INT_64.value: "q", DataType.FLOAT.value: "f", DataType.DOUBLE.value: "d"}
TIMESTAMP_DESCRIPTOR = (0, 8, DataType.INT_64.value)

# An absolute KITTI-360 timestamp (2013-05-28 08:46:02.491409588 as UTC), to exercise the full 64-bit range in use
T0 = 1369730762491409588


def make_stream(name: str, type_declaration: str, mapping: dict[str, str]) -> DataStreamDefinition:
    stream = DataStreamDefinition(name=name)
    stream.type_declaration = type_declaration
    stream.field_name_mappings = mapping
    return stream


def make_bag(timestamp_ns: int | None, **values) -> PropertyBag:
    bag = PropertyBag()
    if timestamp_ns is not None:
        bag.timestamp_ns = timestamp_ns
    for key, value in values.items():
        setattr(bag, key, value)
    return bag


def read_pack(path: Path) -> dict:
    data = path.read_bytes()

    assert data[0:4] == b"AVIS"
    version = data[4]
    page_size, page_count = struct.unpack_from("<II", data, 5)
    stream_count = data[13]

    offset = 14
    streams = []
    for _ in range(stream_count):
        (first_page,) = struct.unpack_from("<I", data, offset)
        field_count = data[offset + 4]
        fields = [tuple(data[offset + 5 + i * 3:offset + 8 + i * 3]) for i in range(field_count)]
        offset += 5 + field_count * 3
        streams.append({"first_page": first_page, "fields": fields})

    data_offset = offset
    assert len(data) == data_offset + page_count * page_size

    pages = []
    for index in range(page_count):
        page_start = data_offset + index * page_size
        prev_page, next_page, record_count = struct.unpack_from("<III", data, page_start)
        pages.append({"prev": prev_page, "next": next_page, "count": record_count, "start": page_start + 12})

    # Follow each stream's page chain and decode its records; field 0 is always the timestamp
    for stream in streams:
        assert stream["fields"][0] == TIMESTAMP_DESCRIPTOR
        record_size = sum(size for _, size, _ in stream["fields"])
        record_format = "<" + "".join(STRUCT_CODES[data_type] for _, _, data_type in stream["fields"])
        assert struct.calcsize(record_format) == record_size
        values = []
        page_index = stream["first_page"]
        previous = NO_PAGE
        while page_index != NO_PAGE:
            page = pages[page_index]
            assert page["prev"] == previous
            for record in range(page["count"]):
                values.append(struct.unpack_from(record_format, data, page["start"] + record * record_size))
            previous = page_index
            page_index = page["next"]
        stream["records"] = values

    return {"version": version, "page_size": page_size, "page_count": page_count, "streams": streams, "pages": pages}


def write_pack(tmp_path: Path, page_size: int, streams: list[tuple[DataStreamDefinition, list[PropertyBag]]]) -> dict:
    definition = PackDefinition(name="test", output_path=tmp_path / "out.bin", output_format="pack")
    collector = DataCollector()
    for stream, bags in streams:
        definition.add_data_stream(stream)
        for bag in bags:
            collector.add_property_bag(collection_id=stream.name, property_bag=bag)

    PackFormat(page_size=page_size).write(pack_definition=definition, data_collector=collector)
    return read_pack(definition.output_path)


def test_round_trips_header_descriptors_and_records(tmp_path):
    # 12-byte page header + 3 GPS records of 32 bytes = 108 bytes; 4 orientation records of 20 bytes fit too
    positions = [make_bag(T0 + i * 10_000_000, lat=float(i), lon=float(i) + 0.5, alt=float(-i)) for i in range(7)]
    orientations = [make_bag(T0 + i, roll=float(i), pitch=2.0, yaw=3.0) for i in range(2)]

    pack = write_pack(tmp_path, page_size=108, streams=[
        (make_stream("Position", "gps", {"x": "lat", "y": "lon", "z": "alt"}), positions),
        (make_stream("Orientation", "orientation", {"rotation_x": "roll", "rotation_y": "pitch", "rotation_z": "yaw"}), orientations),
    ])

    assert pack["version"] == 3
    assert pack["page_size"] == 108
    assert pack["page_count"] == 4

    position, orientation = pack["streams"]
    double_type, float_type = DataType.DOUBLE.value, DataType.FLOAT.value
    assert position["fields"] == [TIMESTAMP_DESCRIPTOR, (8, 8, double_type), (16, 8, double_type), (24, 8, double_type)]
    assert orientation["fields"] == [TIMESTAMP_DESCRIPTOR, (8, 4, float_type), (12, 4, float_type), (16, 4, float_type)]

    assert position["first_page"] == 0
    assert orientation["first_page"] == 3
    assert position["records"] == [(T0 + i * 10_000_000, float(i), float(i) + 0.5, float(-i)) for i in range(7)]
    assert orientation["records"] == [(T0 + i, float(i), 2.0, 3.0) for i in range(2)]


def test_page_links_stop_at_stream_boundaries(tmp_path):
    bags = [make_bag(T0 + i, x=1.0, y=2.0, z=3.0) for i in range(4)]
    pack = write_pack(tmp_path, page_size=76, streams=[
        (make_stream("A", "gps", {}), bags),
        (make_stream("B", "gps", {}), bags),
    ])

    # 2 records per page: each stream gets 2 pages
    links = [(page["prev"], page["next"], page["count"]) for page in pack["pages"]]
    assert links == [(NO_PAGE, 1, 2), (0, NO_PAGE, 2), (NO_PAGE, 3, 2), (2, NO_PAGE, 2)]


def test_empty_stream_has_no_first_page(tmp_path):
    pack = write_pack(tmp_path, page_size=64, streams=[
        (make_stream("Empty", "gps", {}), []),
        (make_stream("Full", "gps", {}), [make_bag(T0, x=1.0, y=2.0, z=3.0)]),
    ])

    assert pack["streams"][0]["first_page"] == NO_PAGE
    assert pack["streams"][0]["records"] == []
    assert pack["streams"][1]["first_page"] == 0


def test_collector_keeps_each_record_once():
    collector = DataCollector()
    first, second = make_bag(T0, x=1.0), make_bag(T0 + 1, x=2.0)
    collector.add_property_bag(collection_id="s", property_bag=first)
    collector.add_property_bag(collection_id="s", property_bag=second)

    assert collector.find_by_id("s") == [first, second]


def test_rejects_page_too_small_for_a_record(tmp_path):
    # A GPS record with its timestamp is 32 bytes; 20 - 12 leaves 8
    with pytest.raises(ConfigurationError):
        write_pack(tmp_path, page_size=20, streams=[(make_stream("A", "gps", {}), [])])


def test_gps_keeps_full_double_precision(tmp_path):
    # A KITTI-360 OXTS position; float32 would round latitude to ~4e-6 degrees (~0.4 m)
    lat, lon, alt = 49.017797948454, 8.4411710361848, 115.01499938965
    pack = write_pack(tmp_path, page_size=64, streams=[
        (make_stream("Position", "gps", {"x": "lat", "y": "lon", "z": "alt"}), [make_bag(T0, lat=lat, lon=lon, alt=alt)]),
    ])

    assert pack["streams"][0]["records"] == [(T0, lat, lon, alt)]


@pytest.mark.parametrize("timestamps", [[T0, T0], [T0 + 1, T0]])
def test_rejects_timestamps_that_do_not_increase(tmp_path, timestamps):
    bags = [make_bag(t, x=1.0, y=2.0, z=3.0) for t in timestamps]
    with pytest.raises(TimestampError, match="don't increase"):
        write_pack(tmp_path, page_size=64, streams=[(make_stream("A", "gps", {}), bags)])

    assert not (tmp_path / "out.bin").exists()


def test_rejects_record_without_timestamp(tmp_path):
    with pytest.raises(TimestampError, match="no timestamp"):
        write_pack(tmp_path, page_size=64, streams=[(make_stream("A", "gps", {}), [make_bag(None, x=1.0, y=2.0, z=3.0)])])
