#include "avis/dataset/pack_file.h"

#include "little_endian.h"

#include "avis/dataset/error.h"
#include "avis/dataset/stream_reader.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <format>
#include <limits>
#include <utility>

namespace avis::dataset
{
    namespace
    {
        using detail::load;

        std::string_view name_of(const data_type type) noexcept
        {
            switch (type)
            {
            case data_type::boolean:
                return "bool";
            case data_type::int8:
                return "int8";
            case data_type::int16:
                return "int16";
            case data_type::int32:
                return "int32";
            case data_type::int64:
                return "int64";
            case data_type::uint8:
                return "uint8";
            case data_type::uint16:
                return "uint16";
            case data_type::uint32:
                return "uint32";
            case data_type::uint64:
                return "uint64";
            case data_type::float32:
                return "float32";
            case data_type::float64:
                return "float64";
            }
            return "unknown";
        }

        constexpr field_descriptor timestamp_field{ .offset = 0, .size = 8, .type = data_type::int64 };
    } // namespace

    std::size_t size_of(const data_type type) noexcept
    {
        switch (type)
        {
        case data_type::boolean:
        case data_type::int8:
        case data_type::uint8:
            return 1;
        case data_type::int16:
        case data_type::uint16:
            return 2;
        case data_type::int32:
        case data_type::uint32:
        case data_type::float32:
            return 4;
        case data_type::int64:
        case data_type::uint64:
        case data_type::float64:
            return 8;
        }
        return 0;
    }

    std::vector<field_descriptor> packed_layout(const std::span<const data_type> types)
    {
        std::vector<field_descriptor> fields;
        fields.reserve(types.size());
        std::size_t offset = 0;
        for (const data_type type : types)
        {
            fields.push_back(
                { .offset = static_cast<std::uint8_t>(offset),
                  .size = static_cast<std::uint8_t>(size_of(type)),
                  .type = type });
            offset += size_of(type);
        }
        return fields;
    }

    bool layout_matches(const stream_info& stream, const std::span<const data_type> types)
    {
        return std::ranges::equal(stream.fields, packed_layout(types));
    }

    std::string describe_layout(const std::span<const field_descriptor> fields)
    {
        std::string text;
        for (const field_descriptor& field : fields)
        {
            if (!text.empty())
            {
                text += ", ";
            }
            text += name_of(field.type);
        }
        return text;
    }

    result<pack_file> pack_file::open(const std::filesystem::path& path)
    {
        result<io::mapped_file> mapping = io::mapped_file::open(path);
        if (!mapping)
        {
            return std::unexpected(std::move(mapping.error()));
        }
        pack_file file;
        file.bytes_ = mapping->bytes();
        file.mapping_ = std::move(*mapping);
        file.source_ = path.filename().string();
        return parse(std::move(file));
    }

    result<pack_file> pack_file::from_bytes(std::vector<std::byte> bytes, std::string source)
    {
        pack_file file;
        file.owned_ = std::move(bytes);
        file.bytes_ = file.owned_;
        file.source_ = std::move(source);
        return parse(std::move(file));
    }

    result<pack_file> pack_file::parse(pack_file file)
    {
        const std::span<const std::byte> bytes = file.bytes_;
        const auto invalid = [&file](const std::string_view message)
        {
            return std::unexpected(
                make_error(dataset_error_kind::pack_invalid, std::format("{}: {}", file.source_, message)));
        };

        if (bytes.size() < pack_header_size)
        {
            return invalid(std::format("{} bytes are shorter than the header", bytes.size()));
        }
        if (std::memcmp(bytes.data(), pack_signature.data(), pack_signature.size()) != 0)
        {
            return invalid("isn't a pack file (no \"AVIS\" signature)");
        }
        const auto version = load<std::uint8_t>(bytes, 4);
        if (version != pack_format_version)
        {
            return invalid(std::format("has format version {}; this build reads {}", version, pack_format_version));
        }
        file.page_size_ = load<std::uint32_t>(bytes, 5);
        file.page_count_ = load<std::uint32_t>(bytes, 9);
        const auto stream_count = load<std::uint8_t>(bytes, 13);
        if (file.page_size_ <= page_header_size)
        {
            return invalid(std::format("a page size of {} bytes leaves no room for records", file.page_size_));
        }

        // Stream descriptors
        std::size_t offset = pack_header_size;
        file.streams_.resize(stream_count);
        for (std::size_t stream = 0; stream < stream_count; ++stream)
        {
            stream_info& info = file.streams_[stream];
            if (bytes.size() - offset < 5)
            {
                return invalid(std::format("the descriptor of stream {} is cut off", stream));
            }
            info.first_page = load<std::uint32_t>(bytes, offset);
            const auto field_count = load<std::uint8_t>(bytes, offset + 4);
            offset += 5;
            if (bytes.size() - offset < std::size_t{ field_count } * 3)
            {
                return invalid(std::format("the descriptor of stream {} is cut off", stream));
            }
            if (field_count == 0)
            {
                return invalid(std::format("stream {} has no fields; field 0 must be the timestamp", stream));
            }
            info.fields.reserve(field_count);
            std::size_t record_size = 0;
            for (std::size_t field = 0; field < field_count; ++field, offset += 3)
            {
                const field_descriptor descriptor{
                    .offset = load<std::uint8_t>(bytes, offset),
                    .size = load<std::uint8_t>(bytes, offset + 1),
                    .type = static_cast<data_type>(load<std::uint8_t>(bytes, offset + 2)),
                };
                if (size_of(descriptor.type) == 0)
                {
                    return invalid(
                        std::format(
                            "field {} of stream {} has the unknown data type {}",
                            field,
                            stream,
                            static_cast<int>(descriptor.type)));
                }
                if (descriptor.size != size_of(descriptor.type))
                {
                    return invalid(
                        std::format(
                            "field {} of stream {} is a {} of {} bytes",
                            field,
                            stream,
                            name_of(descriptor.type),
                            descriptor.size));
                }
                if (descriptor.offset != record_size)
                {
                    return invalid(
                        std::format(
                            "field {} of stream {} is at offset {}, not {} after the fields before it",
                            field,
                            stream,
                            descriptor.offset,
                            record_size));
                }
                if (field == 0 && descriptor != timestamp_field)
                {
                    return invalid(std::format("field 0 of stream {} isn't the int64 timestamp", stream));
                }
                info.fields.push_back(descriptor);
                record_size += descriptor.size;
            }
            info.record_size = record_size;
            if (record_size > file.page_size_ - page_header_size)
            {
                return invalid(
                    std::format(
                        "stream {} has records of {} bytes, which don't fit a page of {} bytes",
                        stream,
                        record_size,
                        file.page_size_));
            }
            info.records_per_page = (file.page_size_ - page_header_size) / record_size;
        }

        // The pages fill the rest of the file exactly
        file.data_offset_ = offset;
        const std::uint64_t expected_size =
            std::uint64_t{ offset } + std::uint64_t{ file.page_count_ } * std::uint64_t{ file.page_size_ };
        if (bytes.size() != expected_size)
        {
            return invalid(
                std::format(
                    "has {} bytes; its header and {} pages of {} bytes take {}",
                    bytes.size(),
                    file.page_count_,
                    file.page_size_,
                    expected_size));
        }

        // Each stream's pages: contiguous, linked both ways, in descriptor order, full but for the last
        std::uint32_t next_page = 0;
        for (std::size_t stream = 0; stream < file.streams_.size(); ++stream)
        {
            stream_info& info = file.streams_[stream];
            if (info.first_page == no_page)
            {
                continue;
            }
            if (info.first_page != next_page)
            {
                return invalid(
                    std::format(
                        "stream {} starts at page {}, not {} after the streams before it",
                        stream,
                        info.first_page,
                        next_page));
            }
            std::uint32_t page = info.first_page;
            while (true)
            {
                if (page >= file.page_count_)
                {
                    return invalid(std::format("stream {} runs past the last page", stream));
                }
                const std::size_t page_offset = file.data_offset_ + std::size_t{ page } * file.page_size_;
                const auto previous = load<std::uint32_t>(bytes, page_offset);
                const auto next = load<std::uint32_t>(bytes, page_offset + 4);
                const auto count = load<std::uint32_t>(bytes, page_offset + 8);
                const std::uint32_t expected_previous = page == info.first_page ? no_page : page - 1;
                if (previous != expected_previous || (next != no_page && next != page + 1))
                {
                    return invalid(
                        std::format(
                            "page {} of stream {} links to pages {} and {}; a stream's pages are contiguous",
                            page,
                            stream,
                            previous,
                            next));
                }
                if (count == 0 || count > info.records_per_page)
                {
                    return invalid(
                        std::format(
                            "page {} of stream {} has {} records; a page holds 1 to {}",
                            page,
                            stream,
                            count,
                            info.records_per_page));
                }
                if (next != no_page && count != info.records_per_page)
                {
                    return invalid(
                        std::format(
                            "page {} of stream {} has {} records but isn't the stream's last; it must hold {}",
                            page,
                            stream,
                            count,
                            info.records_per_page));
                }
                info.record_count += count;
                ++info.page_count;
                if (next == no_page)
                {
                    break;
                }
                page = next;
            }
            next_page = info.first_page + info.page_count;

            for (std::size_t index = 1; index < info.record_count; ++index)
            {
                const std::int64_t before = file.timestamp(stream, index - 1);
                const std::int64_t timestamp = file.timestamp(stream, index);
                if (timestamp <= before)
                {
                    return invalid(
                        std::format(
                            "stream {} has timestamps that don't increase at record {}: {} after {}",
                            stream,
                            index,
                            timestamp,
                            before));
                }
            }
        }
        if (next_page != file.page_count_)
        {
            return invalid(std::format("its streams take {} pages; the header says {}", next_page, file.page_count_));
        }
        return file;
    }

    std::span<const std::byte> pack_file::record(const std::size_t stream, const std::size_t index) const noexcept
    {
        assert(stream < streams_.size() && index < streams_[stream].record_count);
        const stream_info& info = streams_[stream];
        const std::size_t page = info.first_page + index / info.records_per_page;
        const std::size_t offset =
            data_offset_ + page * page_size_ + page_header_size + (index % info.records_per_page) * info.record_size;
        return bytes_.subspan(offset, info.record_size);
    }

    std::int64_t pack_file::timestamp(const std::size_t stream, const std::size_t index) const noexcept
    {
        return load<std::int64_t>(record(stream, index), 0);
    }

    std::optional<std::size_t> pack_file::find(const std::size_t stream, const std::int64_t timestamp_ns) const noexcept
    {
        assert(stream < streams_.size());
        const stream_info& info = streams_[stream];
        if (info.record_count == 0 || timestamp_ns < timestamp(stream, 0))
        {
            return std::nullopt;
        }

        // The last page whose first record is at or before the time
        std::size_t low = 0;
        std::size_t high = info.page_count; // the answer is in [low, high)
        while (high - low > 1)
        {
            const std::size_t middle = low + (high - low) / 2;
            if (timestamp(stream, middle * info.records_per_page) <= timestamp_ns)
            {
                low = middle;
            }
            else
            {
                high = middle;
            }
        }

        // Then the last record of that page at or before it
        std::size_t first = low * info.records_per_page;
        std::size_t last = std::min(first + info.records_per_page, info.record_count); // [first, last)
        while (last - first > 1)
        {
            const std::size_t middle = first + (last - first) / 2;
            if (timestamp(stream, middle) <= timestamp_ns)
            {
                first = middle;
            }
            else
            {
                last = middle;
            }
        }
        return first;
    }
} // namespace avis::dataset
