"""
The sequence pack's binary formats: the pack file (.avs), the blob file (.avd) and the payloads it holds. All values are
little-endian and nothing is aligned. The formats are described in docs/design/04-scenario-and-dataset.md §4.2; keep the
two in step.

Pack file (version 3):

    File header (14 bytes):
        4 bytes   Signature "AVIS"
        u8        Format version
        u32       Page size in bytes (every page is exactly this size, including its page header)
        u32       Total number of pages in the file
        u8        Number of data streams

    Stream descriptor (one per data stream, in configuration order):
        u32       Index of the stream's first page (NO_PAGE when the stream is empty)
        u8        Number of fields, including the timestamp
        per field (field 0 is always the timestamp: offset 0, size 8, INT_64):
            u8    Field offset in bytes from the start of the record
            u8    Field size in bytes
            u8    Field data type (DataType value)

    Pages follow directly after the last stream descriptor. Page n starts at data_offset + n * page_size. All pages of a
    stream are contiguous, and streams follow one another in descriptor order.

    Page:
        u32       Index of the previous page of the same stream (NO_PAGE for the first page)
        u32       Index of the next page of the same stream (NO_PAGE for the last page)
        u32       Number of records on this page
        records   Packed fields, no alignment
        padding   Zero bytes up to page_size

    Record:
        i64       Timestamp in nanoseconds since the Unix epoch (strictly increasing within a stream)
        ...       The type declaration's fields, in declaration order

Blob file (version 1), the payloads of a stream of variable-size records:

    File header (16 bytes):
        4 bytes   Signature "AVBL"
        u32       Format version
        u64       Number of payloads
    Payloads, back to back, in record order. An index record's offset counts from the start of the file, so the first
    payload is at offset 16. The index stream is authoritative; the blob file has no other structure.

Lidar sweep payload:
    u32           Number of points
    u8            Channel mask (bit 0 intensity, bit 1 ring, bit 2 time offset; the other bits are zero)
    f32x3 × n     Positions in the sensor frame, one block
    per present channel, in bit order, one block each:
        f32 × n   Intensity
        u8 × n    Ring
        i32 × n   Time offset in nanoseconds from the record's timestamp

Camera image payload: the source's encoded bytes, unchanged (PNG for KITTI-360).
"""

from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass
from enum import IntFlag
import logging
from os import SEEK_SET
from pathlib import Path
import struct
from typing import Any, BinaryIO, Callable

import numpy as np

from data_trace.exceptions import ConfigurationError, PackFormatError, TimestampError, UnknownFormat
from data_trace.formats.format import FileWriter, Format
from data_trace.pack.data_collector import DataCollector
from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.pack.pack_definition import PackDefinition
from data_trace.pack.timestamps import TIMESTAMP_PROPERTY
from data_trace.types.type_declaration import TypeDeclaration

logger = logging.getLogger()

PACK_SIGNATURE = b"AVIS"
PACK_VERSION = 3
NO_PAGE = 0xFFFFFFFF
FILE_HEADER_SIZE = 14
PAGE_COUNT_OFFSET = 9
PAGE_HEADER_SIZE = 12
DEFAULT_PAGE_SIZE = 8192
TIMESTAMP_FIELD = Field(name=TIMESTAMP_PROPERTY, data_type=DataType.INT_64)

BLOB_SIGNATURE = b"AVBL"
BLOB_VERSION = 1
BLOB_HEADER_SIZE = 16
BLOB_PAYLOAD_COUNT_OFFSET = 8
MAX_PAYLOAD_SIZE = 0xFFFFFFFF

STRUCT_CODES = {
    DataType.BOOL: "?",
    DataType.INT_8: "b",
    DataType.INT_16: "h",
    DataType.INT_32: "i",
    DataType.INT_64: "q",
    DataType.UNSIGNED_INT_8: "B",
    DataType.UNSIGNED_INT_16: "H",
    DataType.UNSIGNED_INT_32: "I",
    DataType.UNSIGNED_INT_64: "Q",
    DataType.FLOAT: "f",
    DataType.DOUBLE: "d",
}


def find_type_declaration(name: str) -> TypeDeclaration:
    for type_declaration in TypeDeclaration.__subclasses__():
        if type_declaration.name() == name:
            return type_declaration()

    raise UnknownFormat(f"Configuration contains reference to unknown type declaration \"{name}\"")


def record_fields(type_declaration: TypeDeclaration) -> list[Field]:
    """
    The fields of a record of this type: the timestamp, then the type declaration's fields
    """
    return [TIMESTAMP_FIELD] + type_declaration.fields


def record_struct(fields: Sequence[Field]) -> struct.Struct:
    return struct.Struct("<" + "".join(STRUCT_CODES[field.data_type] for field in fields))


@dataclass
class StreamContent:
    """
    One stream of a pack file: its type and its records. A record maps field names (and "timestamp_ns") to values.
    `name` is only used in error messages: the file doesn't store stream names.
    """
    name: str
    type_declaration: TypeDeclaration
    records: Sequence[Mapping[str, Any]]


def validate_fields(stream_name: str, fields: Sequence[Field], page_size: int):
    if len(fields) < 2:
        raise ConfigurationError(f"Data stream \"{stream_name}\" has a type declaration without fields")
    if len(fields) > 0xFF:
        raise ConfigurationError(f"Data stream \"{stream_name}\" has more than 254 fields (255 with the timestamp)")
    if any(field.name == TIMESTAMP_PROPERTY for field in fields[1:]):
        raise ConfigurationError(f"Data stream \"{stream_name}\" declares a field named \"{TIMESTAMP_PROPERTY}\", which is reserved")

    # The last field's offset must fit in a byte; each field's size as well
    record_size = sum(field.size for field in fields)
    last_offset = record_size - fields[-1].size
    if last_offset > 0xFF or any(field.size > 0xFF for field in fields):
        raise ConfigurationError(f"Data stream \"{stream_name}\" has a record layout that does not fit in 8-bit field offsets and sizes")

    if record_size > page_size - PAGE_HEADER_SIZE:
        raise ConfigurationError(f"Data stream \"{stream_name}\" has records of {record_size} bytes that do not fit in a page of {page_size} bytes")


def validate_timestamps(stream_name: str, timestamps: Iterable[Any]):
    previous: int | None = None
    for index, timestamp in enumerate(timestamps):
        if timestamp is None:
            raise TimestampError(f"Record {index} of data stream \"{stream_name}\" has no timestamp")
        if not isinstance(timestamp, int) or isinstance(timestamp, bool) or not -2**63 <= timestamp < 2**63:
            raise TimestampError(f"Record {index} of data stream \"{stream_name}\" has a timestamp that is not a 64-bit integer: {timestamp!r}")
        if previous is not None and timestamp <= previous:
            raise TimestampError(f"Data stream \"{stream_name}\" has timestamps that don't increase at record {index}: {timestamp} after {previous}")

        previous = timestamp


def _value_converter(data_type: DataType) -> Callable[[Any], Any]:
    if data_type == DataType.BOOL:
        return bool
    if data_type in (DataType.FLOAT, DataType.DOUBLE):
        return float
    return int


def write_pack_file(path: Path, streams: Sequence[StreamContent], page_size: int = DEFAULT_PAGE_SIZE):
    """
    Writes a pack file with the given streams, in order. The layout and the timestamps are checked before the file is
    touched, so a bad stream leaves no partial file behind.
    """
    if page_size <= PAGE_HEADER_SIZE or page_size > 0xFFFFFFFF:
        raise ConfigurationError(f"Page size must be larger than {PAGE_HEADER_SIZE} bytes and fit in 32 bits")
    if len(streams) > 0xFF:
        raise ConfigurationError(f"A pack file holds at most 255 data streams, not {len(streams)}")

    stream_fields: list[list[Field]] = []
    for stream in streams:
        fields = record_fields(stream.type_declaration)
        validate_fields(stream_name=stream.name, fields=fields, page_size=page_size)
        stream_fields.append(fields)

    for stream in streams:
        validate_timestamps(stream_name=stream.name, timestamps=(record.get(TIMESTAMP_PROPERTY) for record in stream.records))

    path.parent.mkdir(parents=True, exist_ok=True)

    try:
        _write_pages(path=path, streams=streams, stream_fields=stream_fields, page_size=page_size)
    except BaseException:
        # A value out of its field's range is only found while writing; leave no partial file behind
        path.unlink(missing_ok=True)
        raise


def _write_pages(path: Path, streams: Sequence[StreamContent], stream_fields: list[list[Field]], page_size: int):
    with open(file=path, mode="wb+") as file:
        # File header; the page count is patched in after all pages are written
        file.write(PACK_SIGNATURE)
        file.write(struct.pack("<BII", PACK_VERSION, page_size, 0))
        file.write(struct.pack("<B", len(streams)))

        # Stream descriptors; the first page index is patched in after the pages are written
        first_page_offsets: list[int] = []
        for fields in stream_fields:
            first_page_offsets.append(file.tell())
            file.write(struct.pack("<IB", NO_PAGE, len(fields)))

            offset = 0
            for field in fields:
                file.write(struct.pack("<BBB", offset, field.size, field.data_type.value))
                offset += field.size

        first_pages: list[int] = []
        current_page = 0
        for stream, fields in zip(streams, stream_fields):
            layout = record_struct(fields)
            converters = [_value_converter(field.data_type) for field in fields]
            records_per_page = (page_size - PAGE_HEADER_SIZE) // layout.size
            records = stream.records
            page_total = (len(records) + records_per_page - 1) // records_per_page

            first_pages.append(current_page if page_total else NO_PAGE)

            for page_index in range(page_total):
                chunk = records[page_index * records_per_page:(page_index + 1) * records_per_page]
                is_first = page_index == 0
                is_last = page_index == page_total - 1

                file.write(struct.pack(
                    "<III",
                    NO_PAGE if is_first else current_page - 1,
                    NO_PAGE if is_last else current_page + 1,
                    len(chunk)))

                for record in chunk:
                    try:
                        values = [convert(record[field.name]) for field, convert in zip(fields, converters)]
                    except KeyError as ex:
                        raise ConfigurationError(f"A record of data stream \"{stream.name}\" has no field {ex}") from ex
                    try:
                        file.write(layout.pack(*values))
                    except struct.error as ex:
                        raise ConfigurationError(f"A record of data stream \"{stream.name}\" has a value out of its field's range: {ex}") from ex

                # Fill the remainder of the page so every page has the same size
                file.write(bytes(page_size - PAGE_HEADER_SIZE - len(chunk) * layout.size))

                current_page += 1

        if current_page > 0xFFFFFFFF:
            raise RuntimeError("Pack file contains more pages than can be addressed")

        file.seek(PAGE_COUNT_OFFSET, SEEK_SET)
        file.write(struct.pack("<I", current_page))

        for first_page_offset, first_page in zip(first_page_offsets, first_pages):
            file.seek(first_page_offset, SEEK_SET)
            file.write(struct.pack("<I", first_page))


class _PropertyBagRecord(Mapping[str, Any]):
    """
    A property bag seen as a record: field names go through the data stream's name mapping
    """

    def __init__(self, property_bag, remap: Callable[[str], str]):
        self._property_bag = property_bag
        self._remap = remap

    def __getitem__(self, name: str) -> Any:
        source_name = name if name == TIMESTAMP_PROPERTY else self._remap(name)
        return getattr(self._property_bag, source_name)

    def get(self, name: str, default: Any = None) -> Any:
        try:
            return self[name]
        except KeyError:
            return default

    def __iter__(self):
        raise NotImplementedError

    def __len__(self) -> int:
        raise NotImplementedError


class PackFormat(Format, FileWriter):
    """
    Writes the data streams of a pack definition into one pack file (the layout is at the top of this module)
    """

    VERSION = PACK_VERSION
    NO_PAGE = NO_PAGE
    FILE_HEADER_SIZE = FILE_HEADER_SIZE
    PAGE_COUNT_OFFSET = PAGE_COUNT_OFFSET
    PAGE_HEADER_SIZE = PAGE_HEADER_SIZE
    TIMESTAMP_FIELD = TIMESTAMP_FIELD

    def __init__(self, page_size: int = DEFAULT_PAGE_SIZE):
        if page_size <= PAGE_HEADER_SIZE or page_size > 0xFFFFFFFF:
            raise ConfigurationError(f"Page size must be larger than {PAGE_HEADER_SIZE} bytes and fit in 32 bits")

        self._page_size = page_size

    @staticmethod
    def name() -> str:
        return "pack"

    def write(self, pack_definition: PackDefinition, data_collector: DataCollector):
        if pack_definition.data_stream_count > 0xFF:
            raise ConfigurationError(f"Pack definition \"{pack_definition.name}\" has more than 255 data streams")

        streams = [
            StreamContent(
                name=data_stream.name,
                type_declaration=find_type_declaration(data_stream.type_declaration),
                records=[
                    _PropertyBagRecord(property_bag=data_block, remap=data_stream.remap_name)
                    for data_block in data_collector.find_by_id(collection_id=data_stream.name)
                ])
            for data_stream in pack_definition.data_streams
        ]

        output_path = pack_definition.output_path
        logger.info(f"Writing definition \"{pack_definition.name}\" to file \"{output_path.name}\" in directory \"{output_path.parent}\"")

        write_pack_file(path=output_path, streams=streams, page_size=self._page_size)


class BlobWriter:
    """
    Writes a blob file: append payloads, then close to patch the payload count into the header. Use as a context
    manager.
    """

    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self._path = path
        self._file: BinaryIO | None = open(path, "wb")
        self._file.write(BLOB_SIGNATURE)
        self._file.write(struct.pack("<IQ", BLOB_VERSION, 0))
        self._offset = BLOB_HEADER_SIZE
        self._payload_count = 0

    @property
    def payload_count(self) -> int:
        return self._payload_count

    def append(self, payload: bytes) -> tuple[int, int]:
        """
        Appends one payload and returns its offset from the start of the file and its size
        """
        if self._file is None:
            raise RuntimeError(f"Blob file \"{self._path.name}\" is already closed")
        if len(payload) > MAX_PAYLOAD_SIZE:
            raise ConfigurationError(f"A payload of {len(payload)} bytes doesn't fit the index record's 32-bit size")

        offset = self._offset
        self._file.write(payload)
        self._offset += len(payload)
        self._payload_count += 1
        return offset, len(payload)

    def close(self):
        if self._file is None:
            return

        self._file.seek(BLOB_PAYLOAD_COUNT_OFFSET, SEEK_SET)
        self._file.write(struct.pack("<Q", self._payload_count))
        self._file.close()
        self._file = None

    def __enter__(self) -> "BlobWriter":
        return self

    def __exit__(self, exception_type, exception, traceback):
        self.close()


class LidarChannel(IntFlag):
    """
    The optional per-point channels of a lidar sweep, as bits of its channel mask. Their blocks follow the positions in
    bit order.
    """
    intensity = 1
    ring = 2
    time_offset = 4


LIDAR_CHANNEL_DTYPES: dict[LidarChannel, np.dtype] = {
    LidarChannel.intensity: np.dtype("<f4"),
    LidarChannel.ring: np.dtype("u1"),
    LidarChannel.time_offset: np.dtype("<i4"),
}
LIDAR_SWEEP_HEADER = struct.Struct("<IB")


def channel_names(mask: LidarChannel) -> list[str]:
    return [channel.name for channel in LidarChannel if channel & mask]


def channels_from_names(names: Iterable[str]) -> LidarChannel:
    mask = LidarChannel(0)
    for name in names:
        try:
            mask |= LidarChannel[name]
        except KeyError as ex:
            raise ConfigurationError(f"Unknown lidar channel \"{name}\"; known channels: {channel_names(LidarChannel(7))}") from ex
    return mask


@dataclass
class LidarSweep:
    """
    One lidar sweep: positions in the sensor frame (n × 3) and the optional channels, each n values or None
    """
    positions: np.ndarray
    intensity: np.ndarray | None = None
    ring: np.ndarray | None = None
    time_offset: np.ndarray | None = None

    @property
    def point_count(self) -> int:
        return len(self.positions)

    @property
    def channels(self) -> LidarChannel:
        mask = LidarChannel(0)
        for channel in LidarChannel:
            if getattr(self, channel.name) is not None:
                mask |= channel
        return mask

    def encode(self) -> bytes:
        positions = np.asarray(self.positions)
        if positions.ndim != 2 or positions.shape[1] != 3:
            raise ConfigurationError(f"Lidar positions must be n × 3, not {positions.shape}")
        point_count = len(positions)
        if point_count > 0xFFFFFFFF:
            raise ConfigurationError("A lidar sweep holds at most 2³² − 1 points")

        blocks = [LIDAR_SWEEP_HEADER.pack(point_count, self.channels), _block(positions, np.dtype("<f4"), "positions")]
        for channel in LidarChannel:
            values = getattr(self, channel.name)
            if values is None:
                continue
            values = np.asarray(values)
            if values.shape != (point_count,):
                raise ConfigurationError(f"Lidar channel \"{channel.name}\" has shape {values.shape}, not ({point_count},)")
            blocks.append(_block(values, LIDAR_CHANNEL_DTYPES[channel], channel.name))

        return b"".join(blocks)

    @staticmethod
    def decode(payload: bytes) -> "LidarSweep":
        if len(payload) < LIDAR_SWEEP_HEADER.size:
            raise PackFormatError(f"A lidar sweep payload of {len(payload)} bytes is shorter than its header")

        point_count, mask = LIDAR_SWEEP_HEADER.unpack_from(payload, 0)
        if mask & ~0b111:
            raise PackFormatError(f"A lidar sweep has unknown channel bits: {mask:#04x}")
        mask = LidarChannel(mask)

        expected = LIDAR_SWEEP_HEADER.size + point_count * 12 + sum(
            point_count * dtype.itemsize for channel, dtype in LIDAR_CHANNEL_DTYPES.items() if channel & mask)
        if len(payload) != expected:
            raise PackFormatError(f"A lidar sweep of {point_count} points with channels {channel_names(mask)} takes {expected} bytes, not {len(payload)}")

        offset = LIDAR_SWEEP_HEADER.size
        positions = np.frombuffer(payload, dtype="<f4", count=point_count * 3, offset=offset).reshape(point_count, 3)
        offset += point_count * 12

        sweep = LidarSweep(positions=positions)
        for channel, dtype in LIDAR_CHANNEL_DTYPES.items():
            if channel & mask:
                setattr(sweep, channel.name, np.frombuffer(payload, dtype=dtype, count=point_count, offset=offset))
                offset += point_count * dtype.itemsize

        return sweep


def _block(values: np.ndarray, dtype: np.dtype, name: str) -> bytes:
    if np.issubdtype(dtype, np.integer):
        information = np.iinfo(dtype)
        if values.size and (values.min() < information.min or values.max() > information.max):
            raise ConfigurationError(f"Lidar {name} has values outside the range of {dtype}")
        if not np.issubdtype(values.dtype, np.integer):
            raise ConfigurationError(f"Lidar {name} must be integers, not {values.dtype}")
    return np.ascontiguousarray(values, dtype=dtype).tobytes()
