"""
Reads what format_pack.py writes: pack files (.avs) and blob files (.avd). The Python side reads sequence packs for the
tests and for the world builder; the run-time reader is avis::dataset (task 16.8).
"""

from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path
import struct
from typing import Any

from data_trace.exceptions import PackFormatError
from data_trace.formats.format_pack import (
    BLOB_HEADER_SIZE, BLOB_SIGNATURE, BLOB_VERSION, FILE_HEADER_SIZE, NO_PAGE, PACK_SIGNATURE, PACK_VERSION,
    PAGE_HEADER_SIZE, STRUCT_CODES, record_fields)
from data_trace.pack.data_type import DataType
from data_trace.pack.timestamps import TIMESTAMP_PROPERTY
from data_trace.types.type_declaration import TypeDeclaration


@dataclass(frozen=True)
class FieldDescriptor:
    offset: int
    size: int
    data_type: DataType


@dataclass
class StreamRecords:
    """
    One stream as read from a pack file: its field layout and its records as tuples, timestamp first
    """
    fields: list[FieldDescriptor]
    records: list[tuple]

    @property
    def timestamps(self) -> list[int]:
        return [record[0] for record in self.records]

    def matches(self, type_declaration: TypeDeclaration) -> bool:
        expected = []
        offset = 0
        for field in record_fields(type_declaration):
            expected.append(FieldDescriptor(offset=offset, size=field.size, data_type=field.data_type))
            offset += field.size
        return expected == self.fields

    def as_dicts(self, type_declaration: TypeDeclaration) -> list[dict[str, Any]]:
        """
        The records keyed by field name; raises when the stream's layout isn't the type's
        """
        if not self.matches(type_declaration):
            raise PackFormatError(f"The stream's field layout isn't that of type \"{type_declaration.name()}\"")
        names = [TIMESTAMP_PROPERTY] + [field.name for field in type_declaration.fields]
        return [dict(zip(names, record)) for record in self.records]


@dataclass
class PackFile:
    version: int
    page_size: int
    page_count: int
    streams: list[StreamRecords]


def read_pack_file(path: Path) -> PackFile:
    data = path.read_bytes()

    if len(data) < FILE_HEADER_SIZE or data[0:4] != PACK_SIGNATURE:
        raise PackFormatError(f"\"{path.name}\" isn't a pack file")
    version = data[4]
    if version != PACK_VERSION:
        raise PackFormatError(f"\"{path.name}\" has format version {version}; only version {PACK_VERSION} is read")
    page_size, page_count = struct.unpack_from("<II", data, 5)
    stream_count = data[13]

    offset = FILE_HEADER_SIZE
    descriptors: list[tuple[int, list[FieldDescriptor]]] = []
    try:
        for _ in range(stream_count):
            first_page, field_count = struct.unpack_from("<IB", data, offset)
            offset += 5
            fields = []
            for _ in range(field_count):
                field_offset, size, data_type = struct.unpack_from("<BBB", data, offset)
                fields.append(FieldDescriptor(offset=field_offset, size=size, data_type=DataType(data_type)))
                offset += 3
            descriptors.append((first_page, fields))
    except (struct.error, ValueError) as ex:
        raise PackFormatError(f"\"{path.name}\" has invalid stream descriptors: {ex}") from ex

    data_offset = offset
    if len(data) != data_offset + page_count * page_size:
        raise PackFormatError(f"\"{path.name}\" is {len(data)} bytes, not the {data_offset + page_count * page_size} its header implies")

    streams = []
    for first_page, fields in descriptors:
        if not fields or fields[0] != FieldDescriptor(offset=0, size=8, data_type=DataType.INT_64):
            raise PackFormatError(f"\"{path.name}\" has a stream whose first field isn't the timestamp")
        layout = struct.Struct("<" + "".join(STRUCT_CODES[field.data_type] for field in fields))
        if layout.size != sum(field.size for field in fields):
            raise PackFormatError(f"\"{path.name}\" has a stream with field sizes that don't match their types")

        records = []
        previous = NO_PAGE
        page_index = first_page
        while page_index != NO_PAGE:
            if page_index >= page_count:
                raise PackFormatError(f"\"{path.name}\" links to page {page_index} of {page_count}")
            page_start = data_offset + page_index * page_size
            previous_page, next_page, record_count = struct.unpack_from("<III", data, page_start)
            if previous_page != previous:
                raise PackFormatError(f"\"{path.name}\" page {page_index} links back to {previous_page}, not {previous}")
            if PAGE_HEADER_SIZE + record_count * layout.size > page_size:
                raise PackFormatError(f"\"{path.name}\" page {page_index} claims more records than fit")
            records.extend(layout.iter_unpack(data[page_start + PAGE_HEADER_SIZE:page_start + PAGE_HEADER_SIZE + record_count * layout.size]))
            previous = page_index
            page_index = next_page

        streams.append(StreamRecords(fields=fields, records=records))

    return PackFile(version=version, page_size=page_size, page_count=page_count, streams=streams)


class BlobReader:
    """
    Reads payloads from a blob file by the offset and size of their index record
    """

    def __init__(self, path: Path):
        self._path = path
        self._data = path.read_bytes()
        if len(self._data) < BLOB_HEADER_SIZE or self._data[0:4] != BLOB_SIGNATURE:
            raise PackFormatError(f"\"{path.name}\" isn't a blob file")
        version, self._payload_count = struct.unpack_from("<IQ", self._data, 4)
        if version != BLOB_VERSION:
            raise PackFormatError(f"\"{path.name}\" has blob format version {version}; only version {BLOB_VERSION} is read")

    @property
    def payload_count(self) -> int:
        return self._payload_count

    def read(self, offset: int, size: int) -> bytes:
        if offset < BLOB_HEADER_SIZE or offset + size > len(self._data):
            raise PackFormatError(f"\"{self._path.name}\" has no payload of {size} bytes at offset {offset}")
        return self._data[offset:offset + size]

    def payloads(self, index_records: list[dict[str, Any]]) -> Iterator[bytes]:
        for record in index_records:
            yield self.read(offset=record["offset"], size=record["size"])
