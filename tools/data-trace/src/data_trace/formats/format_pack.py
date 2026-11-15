import logging
from os import SEEK_SET
import struct
from typing import Any, Generator, TypeVar

from data_trace.exceptions import ConfigurationError, UnknownFormat
from data_trace.formats.format import FileWriter, Format
from data_trace.pack.data_collector import DataCollector
from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.pack.pack_definition import PackDefinition
from data_trace.types.type_declaration import TypeDeclaration

logger = logging.getLogger()
Element = TypeVar("Element")


class PackFormat(Format, FileWriter):
    """
    Writes data streams into the AVIS pack format (version 2). All values are little-endian.

    File header:
        4 bytes   Signature "AVIS"
        u8        Format version
        u32       Page size in bytes (every page is exactly this size, including its page header)
        u32       Total number of pages in the file
        u8        Number of data streams

    Stream descriptor (one per data stream, in configuration order):
        u32       Index of the stream's first page (NO_PAGE when the stream is empty)
        u8        Number of fields
        per field:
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
    """

    VERSION = 2
    NO_PAGE = 0xFFFFFFFF
    FILE_HEADER_SIZE = 14
    PAGE_COUNT_OFFSET = 9
    PAGE_HEADER_SIZE = 12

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

        type_decls = [self._build_type_declaration(type_decl=data_stream.type_declaration)
                      for data_stream in pack_definition.data_streams]
        for data_stream, type_decl in zip(pack_definition.data_streams, type_decls):
            self._validate_type_declaration(data_stream_name=data_stream.name, type_decl=type_decl)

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
            for type_decl in type_decls:
                first_page_offsets.append(file.tell())
                file.write(self._u32(self.NO_PAGE))

                file.write(self._u8(type_decl.field_count))

                offset = 0
                for field in type_decl.fields:
                    file.write(self._u8(offset))
                    file.write(self._u8(field.size))
                    file.write(self._u8(field.data_type.value))

                    offset += field.size

            # Write stream data
            first_pages: list[int] = []
            current_page = 0
            for data_stream, type_decl in zip(pack_definition.data_streams, type_decls):
                records_per_page = (self._page_size - self.PAGE_HEADER_SIZE) // type_decl.block_size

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
                        for field in type_decl.fields:
                            value = getattr(data_block, data_stream.remap_name(field.name))
                            file.write(self._to_bytes(field=field, value=value))

                    # Fill the remainder of the page so every page has the same size
                    padding = self._page_size - self.PAGE_HEADER_SIZE - len(chunk) * type_decl.block_size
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

    def _validate_type_declaration(self, data_stream_name: str, type_decl: TypeDeclaration):
        if type_decl.field_count == 0:
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has a type declaration without fields")
        if type_decl.field_count > 0xFF:
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has more than 255 fields")

        # The last field's offset must fit in a byte; each field's size as well
        last_offset = type_decl.block_size - type_decl.fields[-1].size
        if last_offset > 0xFF or any(field.size > 0xFF for field in type_decl.fields):
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has a record layout that does not fit in 8-bit field offsets and sizes")

        if type_decl.block_size > self._page_size - self.PAGE_HEADER_SIZE:
            raise ConfigurationError(f"Data stream \"{data_stream_name}\" has records of {type_decl.block_size} bytes that do not fit in a page of {self._page_size} bytes")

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
