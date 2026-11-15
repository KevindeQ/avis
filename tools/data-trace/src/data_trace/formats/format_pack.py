import logging
from os import SEEK_SET
import struct
from typing import Any, Generator, TypeVar

from data_trace.exceptions import ConfigurationError, TimestampError, UnknownFormat
from data_trace.formats.format import FileWriter, Format
from data_trace.formats.property_bag import PropertyBag
from data_trace.pack.data_collector import DataCollector
from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.pack.pack_definition import PackDefinition
from data_trace.pack.timestamps import TIMESTAMP_PROPERTY
from data_trace.types.type_declaration import TypeDeclaration

logger = logging.getLogger()
Element = TypeVar("Element")


class PackFormat(Format, FileWriter):
    """
    Writes data streams into the AVIS pack format (version 3). All values are little-endian. The format is described
    in docs/design/04-scenario-and-dataset.md §4.2; keep the two in step.

    File header:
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

    Pages follow directly after the last stream descriptor. Page n starts at
    data_offset + n * page_size. All pages of a stream are contiguous.

    Page:
        u32       Index of the previous page of the same stream (NO_PAGE for the first page)
        u32       Index of the next page of the same stream (NO_PAGE for the last page)
        u32       Number of records on this page
        records   Packed fields, no alignment
        padding   Zero bytes up to page_size

    Record:
        i64       Timestamp in nanoseconds since the Unix epoch (strictly increasing within a stream)
        ...       The type declaration's fields, in declaration order
    """

    VERSION = 3
    NO_PAGE = 0xFFFFFFFF
    FILE_HEADER_SIZE = 14
    PAGE_COUNT_OFFSET = 9
    PAGE_HEADER_SIZE = 12
    TIMESTAMP_FIELD = Field(name=TIMESTAMP_PROPERTY, data_type=DataType.INT_64)

    def __init__(self, page_size: int = 8192):
        if page_size <= self.PAGE_HEADER_SIZE or page_size > 0xFFFFFFFF:
            raise ConfigurationError(f"Page size must be larger than {self.PAGE_HEADER_SIZE} bytes and fit in 32 bits")

        self._page_size = page_size

    @staticmethod
    def name() -> str:
        return "pack"

    def write(self, pack_definition: PackDefinition, data_collector: DataCollector):
        # Validate the layout before touching the output file
        if pack_definition.data_stream_count > 0xFF:
            raise ConfigurationError(f"Pack definition \"{pack_definition.name}\" has more than 255 data streams")

        # Every record starts with the timestamp, followed by the type declaration's fields
        stream_fields: list[list[Field]] = []
        for data_stream in pack_definition.data_streams:
            type_decl = self._build_type_declaration(type_decl=data_stream.type_declaration)
            fields = [self.TIMESTAMP_FIELD] + type_decl.fields
            self._validate_fields(data_stream_name=data_stream.name, fields=fields)
            stream_fields.append(fields)

        # Check the timestamps before writing anything, so a bad stream leaves no partial file behind
        for data_stream in pack_definition.data_streams:
            self._validate_timestamps(
                data_stream_name=data_stream.name,
                data_blocks=data_collector.find_by_id(collection_id=data_stream.name))

        # Ensure the output folder exists
        output_path = pack_definition.output_path
        output_path.parent.mkdir(parents=True, exist_ok=True)

        logger.info(f"Writing definition \"{pack_definition.name}\" to file \"{output_path.name}\" in directory \"{output_path.parent}\"")

        with open(file=output_path, mode="wb+") as file:
            # Write file header. The page count is patched in after all pages are written.
            file.write(self._signature())
            file.write(self._u8(self.VERSION))
            file.write(self._u32(self._page_size))
            file.write(self._u32(0))
            file.write(self._u8(pack_definition.data_stream_count))

            # Write stream descriptors. The first page index is patched in after the pages are written.
            first_page_offsets: list[int] = []
            for fields in stream_fields:
                first_page_offsets.append(file.tell())
                file.write(self._u32(self.NO_PAGE))

                file.write(self._u8(len(fields)))

                offset = 0
                for field in fields:
                    file.write(self._u8(offset))
                    file.write(self._u8(field.size))
                    file.write(self._u8(field.data_type.value))

                    offset += field.size

            # Write stream data
            first_pages: list[int] = []
            current_page = 0
            for data_stream, fields in zip(pack_definition.data_streams, stream_fields):
                record_size = sum(field.size for field in fields)
                records_per_page = (self._page_size - self.PAGE_HEADER_SIZE) // record_size

                data_blocks = data_collector.find_by_id(collection_id=data_stream.name)
                chunks = list(self._chunks(lst=data_blocks, chunk_size=records_per_page))

                first_pages.append(current_page if chunks else self.NO_PAGE)

                for chunk_index, chunk in enumerate(chunks):
                    is_first = chunk_index == 0
                    is_last = chunk_index == len(chunks) - 1

                    file.write(self._u32(self.NO_PAGE if is_first else current_page - 1))
                    file.write(self._u32(self.NO_PAGE if is_last else current_page + 1))
                    file.write(self._u32(len(chunk)))

                    for data_block in chunk:
                        file.write(self._to_bytes(field=self.TIMESTAMP_FIELD, value=getattr(data_block, TIMESTAMP_PROPERTY)))
                        for field in fields[1:]:
                            value = getattr(data_block, data_stream.remap_name(field.name))
                            file.write(self._to_bytes(field=field, value=value))

                    # Fill the remainder of the page so every page has the same size
                    padding = self._page_size - self.PAGE_HEADER_SIZE - len(chunk) * record_size
                    file.write(bytes(padding))

                    current_page += 1

            if current_page > 0xFFFFFFFF:
                raise RuntimeError("Pack file contains more pages than can be addressed")

            # Fill in the total number of pages
            file.seek(self.PAGE_COUNT_OFFSET, SEEK_SET)
            file.write(self._u32(current_page))

            # Fill in the first page index of each data stream
            for first_page_offset, first_page in zip(first_page_offsets, first_pages):
                file.seek(first_page_offset, SEEK_SET)
                file.write(self._u32(first_page))

    def _validate_fields(self, data_stream_name: str, fields: list[Field]):
        if len(fields) < 2:
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has a type declaration without fields")
        if len(fields) > 0xFF:
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has more than 254 fields (255 with the timestamp)")
        if any(field.name == TIMESTAMP_PROPERTY for field in fields[1:]):
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" declares a field named \"{TIMESTAMP_PROPERTY}\", which is reserved")

        # The last field's offset must fit in a byte; each field's size as well
        record_size = sum(field.size for field in fields)
        last_offset = record_size - fields[-1].size
        if last_offset > 0xFF or any(field.size > 0xFF for field in fields):
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has a record layout that does not fit in 8-bit field offsets and sizes")

        if record_size > self._page_size - self.PAGE_HEADER_SIZE:
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has records of {record_size} bytes that do not fit in a page of {self._page_size} bytes")

    def _validate_timestamps(self, data_stream_name: str, data_blocks: list[PropertyBag]):
        previous: int | None = None
        for index, data_block in enumerate(data_blocks):
            try:
                timestamp = getattr(data_block, TIMESTAMP_PROPERTY)
            except KeyError as ex:
                raise TimestampError(f"Record {index} of data stream \"{data_stream_name}\" has no timestamp") from ex

            if not isinstance(timestamp, int) or not -2**63 <= timestamp < 2**63:
                raise TimestampError(f"Record {index} of data stream \"{data_stream_name}\" has a timestamp that is not a 64-bit integer: {timestamp!r}")
            if previous is not None and timestamp <= previous:
                raise TimestampError(f"Data stream \"{data_stream_name}\" has timestamps that don't increase at record {index}: {timestamp} after {previous}")

            previous = timestamp

    def _signature(self) -> bytes:
        return "AVIS".encode()

    def _u8(self, value: int) -> bytes:
        return value.to_bytes(length=1, byteorder="little", signed=False)

    def _u32(self, value: int) -> bytes:
        return value.to_bytes(length=4, byteorder="little", signed=False)

    def _chunks(self, lst: list[Element], chunk_size: int) -> Generator[list[Element], None, None]:
        for index in range(0, len(lst), chunk_size):
            yield lst[index:index + chunk_size]

    def _to_bytes(self, field: Field, value: Any) -> bytes:
        def int_value_mapper(f: Field, v: Any) -> bytes:
            return int(v).to_bytes(length=f.size, byteorder="little", signed=f.signed)

        def float_value_mapper(f: Field, v: Any) -> bytes:
            return struct.pack("<f", float(v))

        def double_value_mapper(f: Field, v: Any) -> bytes:
            return struct.pack("<d", float(v))

        value_map_func = {
            DataType.BOOL: lambda f, v: bool(v).to_bytes(length=f.size, byteorder="little", signed=f.signed),

            DataType.INT_8: int_value_mapper,
            DataType.INT_16: int_value_mapper,
            DataType.INT_32: int_value_mapper,
            DataType.INT_64: int_value_mapper,

            DataType.UNSIGNED_INT_8: int_value_mapper,
            DataType.UNSIGNED_INT_16: int_value_mapper,
            DataType.UNSIGNED_INT_32: int_value_mapper,
            DataType.UNSIGNED_INT_64: int_value_mapper,

            DataType.FLOAT: float_value_mapper,
            DataType.DOUBLE: double_value_mapper
        }.get(field.data_type)

        if value_map_func is None:
            raise ValueError(f"Unknown data type \"{field.data_type.name}\"")

        return value_map_func(field, value)

    def _build_type_declaration(self, type_decl: str) -> TypeDeclaration:
        for type_declaration in TypeDeclaration.__subclasses__():
            if type_declaration.name() == type_decl:
                return type_declaration()

        raise UnknownFormat(f"Configuration contains reference to unknown type declaration \"{type_decl}\"")
