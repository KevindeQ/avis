#ifndef AVIS_DATASET_PACK_FILE_H
#define AVIS_DATASET_PACK_FILE_H

// The pack file (.avs) of a sequence pack, format 3 (docs/design/04-scenario-and-dataset.md §4.2; the Python writer is
// tools/data-trace/src/data_trace/formats/format_pack.py): a header, one descriptor per stream, then fixed-size pages
// of timestamped fixed-size records. The whole file is checked when it's opened, so a reader can trust every page and
// timestamp afterwards. Typed access to one stream is stream_reader (stream_reader.h).

#include "avis/error.h"
#include "avis/io/mapped_file.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::dataset
{
    inline constexpr std::array<char, 4> pack_signature{ 'A', 'V', 'I', 'S' };
    inline constexpr std::uint8_t pack_format_version = 3;
    inline constexpr std::size_t pack_header_size = 14;
    inline constexpr std::size_t page_header_size = 12; // previous page, next page, record count
    inline constexpr std::uint32_t no_page = 0xFFFF'FFFF;

    // A field's data type (04 §4.2)
    enum class data_type : std::uint8_t
    {
        boolean = 1,
        int8 = 2,
        int16 = 3,
        int32 = 4,
        int64 = 5,
        uint8 = 6,
        uint16 = 7,
        uint32 = 8,
        uint64 = 9,
        float32 = 10,
        float64 = 11
    };

    // The size in bytes of a value of the type; 0 for a value that isn't a data type
    std::size_t size_of(data_type type) noexcept;

    struct field_descriptor
    {
        std::uint8_t offset = 0; // from the start of the record
        std::uint8_t size = 0;
        data_type type = data_type::int64;

        bool operator==(const field_descriptor&) const = default;
    };

    // The field layout of records whose fields have these types, packed in order (the writer's layout)
    std::vector<field_descriptor> packed_layout(std::span<const data_type> types);

    // One stream of a pack file as its descriptor and pages say
    struct stream_info
    {
        std::vector<field_descriptor> fields; // field 0 is the timestamp: offset 0, size 8, int64
        std::size_t record_size = 0;
        std::size_t records_per_page = 0; // ⌊(page_size − 12) / record_size⌋
        std::uint32_t first_page = no_page; // no_page for an empty stream
        std::uint32_t page_count = 0;
        std::size_t record_count = 0;
    };

    // An opened pack file. Move-only; a stream_reader refers to it, so it mustn't move while one is in use.
    class pack_file
    {
    public:
        pack_file() = default; // no streams
        pack_file(pack_file&&) noexcept = default;
        pack_file& operator=(pack_file&&) noexcept = default;
        pack_file(const pack_file&) = delete;
        pack_file& operator=(const pack_file&) = delete;

        // Memory-maps the file and checks it; io errors when it can't be mapped. Fails with dataset_error_kind::
        // pack_invalid for anything that doesn't fit 04 §4.2: the signature, a version other than 3, the page size,
        // a descriptor (field 0 not the timestamp, an unknown data type, a size that isn't its type's, fields that
        // aren't packed in order, records larger than a page), a file size that isn't the header, descriptors and
        // pages, a stream's pages that aren't contiguous, linked or in descriptor order, a page that's empty or not
        // full before the stream's last, timestamps that don't increase.
        static result<pack_file> open(const std::filesystem::path& path);

        // The same over bytes in memory; source names them in messages
        static result<pack_file> from_bytes(std::vector<std::byte> bytes, std::string source = "pack file");

        std::uint32_t page_size() const noexcept
        {
            return page_size_;
        }

        std::uint32_t page_count() const noexcept
        {
            return page_count_;
        }

        std::span<const stream_info> streams() const noexcept
        {
            return streams_;
        }

        // The file's name (or the source given to from_bytes), for messages
        const std::string& source() const noexcept
        {
            return source_;
        }

        // A record's bytes and its timestamp; stream and index must be in range
        std::span<const std::byte> record(std::size_t stream, std::size_t index) const noexcept;
        std::int64_t timestamp(std::size_t stream, std::size_t index) const noexcept;

        // The last record at or before timestamp_ns: a binary search over the stream's pages by their first record,
        // then over the page. Empty before the stream's first record and for an empty stream.
        std::optional<std::size_t> find(std::size_t stream, std::int64_t timestamp_ns) const noexcept;

    private:
        static result<pack_file> parse(pack_file file);

        io::mapped_file mapping_;
        std::vector<std::byte> owned_;
        std::span<const std::byte> bytes_;
        std::string source_;
        std::uint32_t page_size_ = 0;
        std::uint32_t page_count_ = 0;
        std::size_t data_offset_ = 0;
        std::vector<stream_info> streams_;
    };
} // namespace avis::dataset

#endif
