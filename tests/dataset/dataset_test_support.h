#ifndef AVIS_TESTS_DATASET_DATASET_TEST_SUPPORT_H
#define AVIS_TESTS_DATASET_DATASET_TEST_SUPPORT_H

// Shared by the sequence-pack reader tests (docs/tasks/16-geo-and-world-assets.md §16.8): the checked-in fixture
// (task 18.2's straight drive) and small writers of the binary layouts, in the way data_trace writes them, so the
// in-memory tests can build files and break them one byte at a time.

#include "avis/dataset/pack_file.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace avis::tests::dataset
{
    // The straight drive's constants (tools/data-trace/src/data_trace/testing/straight_drive.py)
    inline constexpr std::int64_t time_base_ns = 1'600'000'000'000'000'000;
    inline constexpr std::int64_t frame_period_ns = 100'000'000;
    inline constexpr std::size_t frame_count = 20;
    inline constexpr std::size_t frame_without_pose = 7;
    inline constexpr std::int64_t ins_offset_ns = 2'000'000;
    inline constexpr std::int64_t ins_period_ns = 10'000'000;
    inline constexpr std::size_t ins_count = 191;
    inline constexpr std::int64_t lidar_offset_ns = 3'000'000;
    inline constexpr std::size_t lidar_rings = 4;
    inline constexpr std::size_t lidar_columns = 16;

    inline std::int64_t frame_timestamp(const std::size_t frame)
    {
        return time_base_ns + static_cast<std::int64_t>(frame) * frame_period_ns;
    }

    inline std::filesystem::path fixture_directory()
    {
        return std::filesystem::path{ AVIS_TEST_DATASET_DIRECTORY } / "straight_drive";
    }

    inline std::vector<std::byte> read_bytes(const std::filesystem::path& path)
    {
        std::ifstream stream{ path, std::ios::binary };
        REQUIRE(stream.good());
        const std::vector<char> characters{ std::istreambuf_iterator<char>{ stream }, {} };
        std::vector<std::byte> bytes(characters.size());
        std::memcpy(bytes.data(), characters.data(), characters.size());
        return bytes;
    }

    inline void write_bytes(const std::filesystem::path& path, const std::span<const std::byte> bytes)
    {
        std::ofstream stream{ path, std::ios::binary | std::ios::trunc };
        REQUIRE(stream.good());
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    // Appends little-endian values
    class byte_writer
    {
    public:
        template<typename T>
            requires std::is_trivially_copyable_v<T>
        byte_writer& put(const T value)
        {
            static_assert(std::endian::native == std::endian::little);
            const auto* const first = reinterpret_cast<const std::byte*>(&value);
            bytes_.insert(bytes_.end(), first, first + sizeof(T));
            return *this;
        }

        byte_writer& put_text(const std::string_view text)
        {
            for (const char c : text)
            {
                bytes_.push_back(static_cast<std::byte>(c));
            }
            return *this;
        }

        byte_writer& put_bytes(const std::span<const std::byte> bytes)
        {
            bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
            return *this;
        }

        byte_writer& pad(const std::size_t count)
        {
            bytes_.insert(bytes_.end(), count, std::byte{ 0 });
            return *this;
        }

        std::size_t size() const noexcept
        {
            return bytes_.size();
        }

        std::vector<std::byte>& bytes() noexcept
        {
            return bytes_;
        }

    private:
        std::vector<std::byte> bytes_;
    };

    // One stream of a pack file to write: its field types (timestamp first) and its records' bytes
    struct test_stream
    {
        std::vector<avis::dataset::data_type> types;
        std::vector<std::vector<std::byte>> records;
    };

    // The pack file format_pack.py writes for these streams
    inline std::vector<std::byte> pack_bytes(const std::vector<test_stream>& streams, const std::uint32_t page_size)
    {
        byte_writer writer;
        writer.put_text("AVIS").put<std::uint8_t>(3).put<std::uint32_t>(page_size).put<std::uint32_t>(0);
        writer.put<std::uint8_t>(static_cast<std::uint8_t>(streams.size()));

        std::vector<std::size_t> first_page_offsets;
        for (const test_stream& stream : streams)
        {
            first_page_offsets.push_back(writer.size());
            writer.put<std::uint32_t>(avis::dataset::no_page)
                .put<std::uint8_t>(static_cast<std::uint8_t>(stream.types.size()));
            std::size_t offset = 0;
            for (const avis::dataset::data_type type : stream.types)
            {
                const auto size = static_cast<std::uint8_t>(avis::dataset::size_of(type));
                writer.put<std::uint8_t>(static_cast<std::uint8_t>(offset))
                    .put<std::uint8_t>(size)
                    .put<std::uint8_t>(static_cast<std::uint8_t>(type));
                offset += size;
            }
        }

        std::uint32_t page = 0;
        std::vector<std::uint32_t> first_pages;
        for (const test_stream& stream : streams)
        {
            std::size_t record_size = 0;
            for (const avis::dataset::data_type type : stream.types)
            {
                record_size += avis::dataset::size_of(type);
            }
            const std::size_t per_page = (page_size - 12) / record_size;
            const std::size_t pages = (stream.records.size() + per_page - 1) / per_page;
            first_pages.push_back(pages > 0 ? page : avis::dataset::no_page);
            for (std::size_t index = 0; index < pages; ++index)
            {
                const std::size_t first = index * per_page;
                const std::size_t count = std::min(per_page, stream.records.size() - first);
                writer.put<std::uint32_t>(index == 0 ? avis::dataset::no_page : page - 1)
                    .put<std::uint32_t>(index + 1 == pages ? avis::dataset::no_page : page + 1)
                    .put<std::uint32_t>(static_cast<std::uint32_t>(count));
                for (std::size_t record = first; record < first + count; ++record)
                {
                    writer.put_bytes(stream.records[record]);
                }
                writer.pad(page_size - 12 - count * record_size);
                ++page;
            }
        }

        std::vector<std::byte>& bytes = writer.bytes();
        std::memcpy(bytes.data() + 9, &page, 4);
        for (std::size_t stream = 0; stream < streams.size(); ++stream)
        {
            std::memcpy(bytes.data() + first_page_offsets[stream], &first_pages[stream], 4);
        }
        return bytes;
    }
} // namespace avis::tests::dataset

#endif
