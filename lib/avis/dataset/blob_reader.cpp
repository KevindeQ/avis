#include "avis/dataset/blob_reader.h"

#include "little_endian.h"

#include "avis/dataset/stream_reader.h"
#include "avis/io/mapped_file.h"
#include "avis/runtime.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>

namespace avis::dataset
{
    using detail::load;

    result<blob_reader> blob_reader::open(
        io::io_context& context, const pack_file& index, const std::filesystem::path& blob, const std::size_t stream)
    {
        if (stream >= index.streams().size())
        {
            return std::unexpected(make_error(
                dataset_error_kind::record_out_of_range,
                std::format(
                    "{}: there's no stream {}; the file has {}", index.source(), stream, index.streams().size())));
        }
        const stream_info& info = index.streams()[stream];
        if (!layout_matches(info, blob_index_record::layout) &&
            !layout_matches(info, camera_index_exposure_record::layout))
        {
            return std::unexpected(make_error(
                dataset_error_kind::stream_layout_mismatch,
                std::format(
                    "{}: stream {} has the fields ({}), not those of index records ({}, or {})",
                    index.source(),
                    stream,
                    describe_layout(info.fields),
                    describe_layout(packed_layout(blob_index_record::layout)),
                    describe_layout(packed_layout(camera_index_exposure_record::layout)))));
        }

        blob_reader reader;
        reader.entries_.reserve(info.record_count);
        for (std::size_t record = 0; record < info.record_count; ++record)
        {
            // Both layouts start with the timestamp, the offset and the size
            const blob_index_record entry = blob_index_record::decode(index.record(stream, record));
            reader.entries_.push_back(
                { .timestamp_ns = entry.timestamp_ns, .offset = entry.offset, .size = entry.size });
        }

        const std::string name = blob.filename().string();
        const auto invalid = [&name](const std::string_view message)
        { return std::unexpected(make_error(dataset_error_kind::blob_invalid, std::format("{}: {}", name, message))); };

        // The header and the payloads' extent, from a mapping that's closed again before any payload is read
        {
            result<io::mapped_file> mapping = io::mapped_file::open(blob);
            if (!mapping)
            {
                return std::unexpected(std::move(mapping.error()));
            }
            const std::span<const std::byte> bytes = mapping->bytes();
            if (bytes.size() < blob_header_size)
            {
                return invalid(std::format("{} bytes are shorter than the header", bytes.size()));
            }
            if (std::memcmp(bytes.data(), blob_signature.data(), blob_signature.size()) != 0)
            {
                return invalid("isn't a blob file (no \"AVBL\" signature)");
            }
            const auto version = load<std::uint32_t>(bytes, 4);
            if (version != blob_format_version)
            {
                return invalid(std::format("has format version {}; this build reads {}", version, blob_format_version));
            }
            const auto payload_count = load<std::uint64_t>(bytes, 8);
            if (payload_count != reader.entries_.size())
            {
                return invalid(
                    std::format(
                        "holds {} payloads; {} stream {} has {} records",
                        payload_count,
                        index.source(),
                        stream,
                        reader.entries_.size()));
            }
            std::uint64_t end = blob_header_size;
            for (std::size_t record = 0; record < reader.entries_.size(); ++record)
            {
                const blob_entry& entry = reader.entries_[record];
                if (entry.offset != end)
                {
                    return invalid(
                        std::format(
                            "record {} is at offset {}, not {} after the payloads before it",
                            record,
                            entry.offset,
                            end));
                }
                end += entry.size;
            }
            if (end != bytes.size())
            {
                return invalid(
                    std::format(
                        "has {} bytes; its header and payloads take {}{}",
                        bytes.size(),
                        end,
                        end > bytes.size() ? " (the file is truncated)" : ""));
            }
        }

        result<io::async_file> file = io::async_file::open(context, blob, io::open_mode::read);
        if (!file)
        {
            return std::unexpected(std::move(file.error()));
        }
        reader.file_ = std::move(*file);
        return reader;
    }

    result<blob_reader>
        blob_reader::open(const pack_file& index, const std::filesystem::path& blob, const std::size_t stream)
    {
        return open(avis::runtime::io_context(), index, blob, stream);
    }

    std::optional<std::size_t> blob_reader::find(const std::int64_t timestamp_ns) const noexcept
    {
        const auto after = std::ranges::upper_bound(entries_, timestamp_ns, {}, &blob_entry::timestamp_ns);
        if (after == entries_.begin())
        {
            return std::nullopt;
        }
        return static_cast<std::size_t>(after - entries_.begin()) - 1;
    }

    blob_read_sender blob_reader::read(const std::size_t index) const
    {
        const std::string name = file_.path().filename().string();
        if (index >= entries_.size())
        {
            return blob_read_sender{ make_error(
                dataset_error_kind::record_out_of_range,
                std::format("{}: has {} payloads; there's no payload {}", name, entries_.size(), index)) };
        }
        const blob_entry& entry = entries_[index];
        std::vector<std::byte> buffer(entry.size);
        io::read_at_sender read = file_.read_at(entry.offset, buffer);
        return blob_read_sender{ std::move(buffer), std::move(read), std::format("{} payload {}", name, index) };
    }

    result<lidar_sweep> decode_lidar_sweep(const std::span<const std::byte> payload)
    {
        const auto invalid = [](const std::string_view message)
        {
            return std::unexpected(
                make_error(dataset_error_kind::blob_invalid, std::format("a lidar sweep {}", message)));
        };
        constexpr std::size_t header_size = 5;
        if (payload.size() < header_size)
        {
            return invalid(std::format("payload of {} bytes is shorter than its header", payload.size()));
        }
        lidar_sweep sweep;
        const auto point_count = std::uint64_t{ load<std::uint32_t>(payload, 0) };
        sweep.channels = load<std::uint8_t>(payload, 4);
        if ((sweep.channels & ~lidar_channel_mask) != 0)
        {
            return invalid(std::format("has unknown channel bits: {:#04x}", sweep.channels));
        }
        const std::uint64_t expected =
            header_size + point_count * 12 + (sweep.has(lidar_intensity) ? point_count * 4 : 0) +
            (sweep.has(lidar_ring) ? point_count : 0) + (sweep.has(lidar_time_offset) ? point_count * 4 : 0);
        if (payload.size() != expected)
        {
            return invalid(
                std::format(
                    "of {} points with channel mask {:#04x} takes {} bytes, not {}",
                    point_count,
                    sweep.channels,
                    expected,
                    payload.size()));
        }

        const auto count = static_cast<std::size_t>(point_count);
        std::size_t offset = header_size;
        sweep.positions.resize(count);
        for (Eigen::Vector3f& position : sweep.positions)
        {
            position = { load<float>(payload, offset),
                         load<float>(payload, offset + 4),
                         load<float>(payload, offset + 8) };
            offset += 12;
        }
        if (sweep.has(lidar_intensity))
        {
            sweep.intensity.resize(count);
            std::memcpy(sweep.intensity.data(), payload.data() + offset, count * 4);
            offset += count * 4;
        }
        if (sweep.has(lidar_ring))
        {
            sweep.ring.resize(count);
            std::memcpy(sweep.ring.data(), payload.data() + offset, count);
            offset += count;
        }
        if (sweep.has(lidar_time_offset))
        {
            sweep.time_offset_ns.resize(count);
            std::memcpy(sweep.time_offset_ns.data(), payload.data() + offset, count * 4);
        }
        return sweep;
    }
} // namespace avis::dataset
