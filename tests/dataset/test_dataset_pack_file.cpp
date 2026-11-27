// Pack files (docs/tasks/16-geo-and-world-assets.md §16.8): every fixed-size stream of the straight drive reads with
// its record count, first and last timestamps and values; find returns the record at or before a time, across pages;
// a wrong record type is stream_layout_mismatch; and in memory, files of several streams and small pages read back
// while every malformed header, descriptor and page is refused.

#include "dataset_test_support.h"

#include "avis/dataset/error.h"
#include "avis/dataset/pack_file.h"
#include "avis/dataset/stream_reader.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::dataset;
using namespace avis::tests::dataset;
using Catch::Matchers::ContainsSubstring;

namespace
{
    pack_file open_fixture(const std::string_view name)
    {
        result<pack_file> file = pack_file::open(fixture_directory() / name);
        REQUIRE(file.has_value());
        return std::move(*file);
    }

    template<pack_record Record>
    stream_reader<Record> require_stream(const pack_file& file, const std::size_t stream = 0)
    {
        result<stream_reader<Record>> reader = stream_reader<Record>::open(file, stream);
        REQUIRE(reader.has_value());
        return *reader;
    }

    // Every record is found at its own time and just after it, and the one before at just before it
    template<pack_record Record>
    void check_find(const stream_reader<Record>& reader)
    {
        REQUIRE_FALSE(reader.empty());
        CHECK_FALSE(reader.find(reader.timestamp(0) - 1).has_value());
        for (std::size_t index = 0; index < reader.size(); ++index)
        {
            const std::int64_t timestamp = reader.timestamp(index);
            CHECK(reader.find(timestamp) == index);
            CHECK(reader.find(timestamp + 1) == index);
            if (index > 0)
            {
                CHECK(reader.find(timestamp - 1) == index - 1);
            }
        }
        CHECK(reader.find(std::numeric_limits<std::int64_t>::max()) == reader.size() - 1);
    }

    std::vector<std::byte> record_of(const std::int64_t timestamp, const auto... values)
    {
        byte_writer writer;
        writer.put(timestamp);
        (writer.put(values), ...);
        return std::move(writer.bytes());
    }

    // Three streams in pages of 64 bytes: a (int64, uint8) of 12 records over three pages of 5, an empty
    // (int64, int32), and an (int64, float64) of 4 records over two pages of 3. The header is 14 bytes, the
    // descriptors 11 each (at 14, 25 and 36), the pages start at 47.
    constexpr std::uint32_t small_page_size = 64;
    constexpr std::size_t data_offset = 47;

    std::vector<std::byte> small_pack()
    {
        test_stream first{ .types = { data_type::int64, data_type::uint8 }, .records = {} };
        for (std::uint8_t index = 0; index < 12; ++index)
        {
            first.records.push_back(record_of(std::int64_t{ 100 } + index * 10, static_cast<std::uint8_t>(index * 2)));
        }
        const test_stream empty{ .types = { data_type::int64, data_type::int32 }, .records = {} };
        test_stream third{ .types = { data_type::int64, data_type::float64 }, .records = {} };
        for (int index = 0; index < 4; ++index)
        {
            third.records.push_back(record_of(std::int64_t{ -50 } + index * 10, 0.25 * index));
        }
        return pack_bytes({ first, empty, third }, small_page_size);
    }

    struct byte_record
    {
        static constexpr std::array layout{ data_type::int64, data_type::uint8 };

        std::int64_t timestamp_ns = 0;
        std::uint8_t value = 0;

        static byte_record decode(const std::span<const std::byte> bytes) noexcept
        {
            byte_record record;
            std::memcpy(&record.timestamp_ns, bytes.data(), 8);
            std::memcpy(&record.value, bytes.data() + 8, 1);
            return record;
        }
    };

    struct double_record
    {
        static constexpr std::array layout{ data_type::int64, data_type::float64 };

        std::int64_t timestamp_ns = 0;
        double value = 0.0;

        static double_record decode(const std::span<const std::byte> bytes) noexcept
        {
            double_record record;
            std::memcpy(&record.timestamp_ns, bytes.data(), 8);
            std::memcpy(&record.value, bytes.data() + 8, 8);
            return record;
        }
    };

    struct int_record
    {
        static constexpr std::array layout{ data_type::int64, data_type::int32 };

        std::int64_t timestamp_ns = 0;

        static int_record decode(std::span<const std::byte>) noexcept
        {
            return {};
        }
    };

    template<typename T>
    void set(std::vector<std::byte>& bytes, const std::size_t offset, const T value)
    {
        std::memcpy(bytes.data() + offset, &value, sizeof(T));
    }

    std::size_t page_offset(const std::size_t page)
    {
        return data_offset + page * small_page_size;
    }
} // namespace

TEST_CASE("the straight drive's fixed-size streams read with their records", "[dataset]")
{
    SECTION("frames.avs: one record per frame, without a pose at frame 7")
    {
        const pack_file file = open_fixture("frames.avs");
        CHECK(file.streams().size() == 1);
        CHECK(file.page_size() == 8192);
        const auto frames = require_stream<frame_record>(file);
        REQUIRE(frames.size() == frame_count);
        CHECK(frames.timestamp(0) == time_base_ns);
        CHECK(frames.timestamp(frame_count - 1) == frame_timestamp(frame_count - 1));
        std::size_t index = 0;
        for (const frame_record record : frames)
        {
            CHECK(record.timestamp_ns == frame_timestamp(index));
            CHECK(record.has_pose == (index != frame_without_pose));
            ++index;
        }
        CHECK(index == frame_count);
        check_find(frames);
    }

    SECTION("poses.avs: 19 poses along x, frame 7 missing")
    {
        const pack_file file = open_fixture("poses.avs");
        const auto poses = require_stream<pose_record>(file);
        REQUIRE(poses.size() == frame_count - 1);
        CHECK(poses.timestamp(0) == time_base_ns);
        CHECK(poses.timestamp(poses.size() - 1) == frame_timestamp(frame_count - 1));

        const pose_record eighth = poses[7];
        CHECK(eighth.timestamp_ns == frame_timestamp(8));
        CHECK(eighth.transform(0, 3) == 8.0);
        CHECK(eighth.transform.leftCols<3>() == Eigen::Matrix3d::Identity());
        CHECK(eighth.transform.col(3).tail<2>() == Eigen::Vector2d::Zero());
        CHECK(eighth.quality == 1);
        CHECK(eighth.sigma == std::array{ 0.02F, 0.02F, 0.05F, 0.001F, 0.001F, 0.002F });
        const geo::rigid_transform pose = eighth.pose();
        CHECK(pose.translation == Eigen::Vector3d{ 8.0, 0.0, 0.0 });
        CHECK(pose.rotation.w() == 1.0);

        // The record at or before frame 7's time is frame 6's
        const std::optional<std::size_t> found = poses.find(frame_timestamp(frame_without_pose));
        REQUIRE(found.has_value());
        CHECK(poses[*found].timestamp_ns == frame_timestamp(6));
        check_find(poses);
    }

    SECTION("ins.avs: 191 records at 100 Hz over six pages")
    {
        const pack_file file = open_fixture("ins.avs");
        const auto ins = require_stream<ins_record>(file);
        REQUIRE(ins.size() == ins_count);
        CHECK(file.streams()[0].records_per_page == 35);
        CHECK(file.streams()[0].page_count == 6);
        CHECK(file.streams()[0].record_size == 228);
        CHECK(ins.timestamp(0) == time_base_ns + ins_offset_ns);
        CHECK(ins.timestamp(ins_count - 1) == time_base_ns + ins_offset_ns + 190 * ins_period_ns);

        for (const std::size_t index : { std::size_t{ 0 }, std::size_t{ 34 }, std::size_t{ 35 }, std::size_t{ 190 } })
        {
            const ins_record record = ins[index];
            const double x = 10.0 * static_cast<double>(index) * 10'000'000 / 1e9;
            CHECK(
                record.timestamp_ns == time_base_ns + ins_offset_ns + static_cast<std::int64_t>(index) * ins_period_ns);
            CHECK(record.latitude_deg == 49.0);
            CHECK(record.longitude_deg == 8.4 + x * 1.3692e-5);
            CHECK(record.altitude_m == 115.0);
            CHECK(record.velocity_east == 10.0);
            CHECK(record.velocity_forward == 10.0);
            CHECK(record.velocity_north == 0.0);
            CHECK(record.acceleration_z == 9.80665);
            CHECK(record.acceleration_up == 9.80665);
            CHECK(record.accuracy_position == 0.02);
            CHECK(record.accuracy_velocity == 0.01);
            CHECK(record.navigation_status == 4);
            CHECK(record.number_of_satellites == 10);
            CHECK(record.position_mode == 4);
            CHECK(record.velocity_mode == 4);
            CHECK(record.orientation_mode == 4);
        }

        // A page boundary: record 35 is the first of the second page
        CHECK(ins.find(ins.timestamp(35)) == 35);
        CHECK(ins.find(ins.timestamp(35) - 1) == 34);
        CHECK(ins.find(frame_timestamp(10)) == 99); // 1 s after the base: the record 2 ms before it is 99's
        check_find(ins);
    }

    SECTION("the index streams of image_00 and velodyne")
    {
        const pack_file camera = open_fixture("image_00.avs");
        const auto images = require_stream<camera_index_exposure_record>(camera);
        REQUIRE(images.size() == frame_count);
        CHECK(images[0].offset == 16);
        CHECK(images[3].exposure_us == 2003.0F);
        CHECK(images[3].gain == 1.0F);
        check_find(images);

        const pack_file lidar = open_fixture("velodyne.avs");
        const auto sweeps = require_stream<lidar_index_record>(lidar);
        REQUIRE(sweeps.size() == frame_count);
        CHECK(sweeps.timestamp(0) == time_base_ns + lidar_offset_ns);
        CHECK(sweeps[0].offset == 16);
        check_find(sweeps);
    }
}

TEST_CASE("a stream read as the wrong record type is stream_layout_mismatch", "[dataset]")
{
    const pack_file frames = open_fixture("frames.avs");
    const auto as_pose = stream_reader<pose_record>::open(frames);
    REQUIRE_FALSE(as_pose.has_value());
    CHECK(is_error(as_pose.error(), dataset_error_kind::stream_layout_mismatch));
    CHECK_THAT(as_pose.error().message, ContainsSubstring("frames.avs") && ContainsSubstring("int64, uint8"));

    const pack_file camera = open_fixture("image_00.avs");
    const auto without_exposure = stream_reader<camera_index_record>::open(camera);
    REQUIRE_FALSE(without_exposure.has_value());
    CHECK(is_error(without_exposure.error(), dataset_error_kind::stream_layout_mismatch));

    const pack_file ins = open_fixture("ins.avs");
    CHECK(is_error(stream_reader<frame_record>::open(ins).error(), dataset_error_kind::stream_layout_mismatch));

    SECTION("a stream or record that isn't there is record_out_of_range")
    {
        const auto second = stream_reader<frame_record>::open(frames, 1);
        REQUIRE_FALSE(second.has_value());
        CHECK(is_error(second.error(), dataset_error_kind::record_out_of_range));

        const auto reader = require_stream<frame_record>(frames);
        CHECK(reader.at(frame_count - 1).has_value());
        const auto past = reader.at(frame_count);
        REQUIRE_FALSE(past.has_value());
        CHECK(is_error(past.error(), dataset_error_kind::record_out_of_range));
    }
}

TEST_CASE("a missing pack file is an io error", "[dataset]")
{
    const result<pack_file> file = pack_file::open(fixture_directory() / "missing.avs");
    REQUIRE_FALSE(file.has_value());
    CHECK(file.error().domain == error_domain::io);
}

TEST_CASE("pack files of several streams and small pages read back", "[dataset][unit]")
{
    result<pack_file> file = pack_file::from_bytes(small_pack(), "small.avs");
    REQUIRE(file.has_value());
    CHECK(file->page_count() == 5);
    REQUIRE(file->streams().size() == 3);
    CHECK(file->streams()[0].first_page == 0);
    CHECK(file->streams()[0].page_count == 3);
    CHECK(file->streams()[0].records_per_page == 5);
    CHECK(file->streams()[1].first_page == no_page);
    CHECK(file->streams()[1].record_count == 0);
    CHECK(file->streams()[2].first_page == 3);
    CHECK(file->streams()[2].record_count == 4);

    const auto first = require_stream<byte_record>(*file, 0);
    REQUIRE(first.size() == 12);
    for (std::size_t index = 0; index < first.size(); ++index)
    {
        CHECK(first[index].timestamp_ns == 100 + static_cast<std::int64_t>(index) * 10);
        CHECK(first[index].value == index * 2);
    }
    check_find(first);
    CHECK(first.find(149) == 4); // the last record of the first page
    CHECK(first.find(150) == 5); // the first of the second

    const auto empty = require_stream<int_record>(*file, 1);
    CHECK(empty.empty());
    CHECK(empty.begin() == empty.end());
    CHECK_FALSE(empty.find(0).has_value());

    const auto third = require_stream<double_record>(*file, 2);
    REQUIRE(third.size() == 4);
    CHECK(third[3].timestamp_ns == -20);
    CHECK(third[3].value == 0.75);
    check_find(third);

    CHECK(is_error(stream_reader<double_record>::open(*file, 0).error(), dataset_error_kind::stream_layout_mismatch));

    SECTION("a file without streams")
    {
        result<pack_file> nothing = pack_file::from_bytes(pack_bytes({}, small_page_size));
        REQUIRE(nothing.has_value());
        CHECK(nothing->streams().empty());
        CHECK(nothing->page_count() == 0);
    }
}

TEST_CASE("malformed pack files are pack_invalid", "[dataset][unit]")
{
    struct malformed
    {
        const char* name;
        std::function<void(std::vector<std::byte>&)> change;
        const char* message;
    };
    const std::vector<malformed> cases{
        { "shorter than the header", [](auto& bytes) { bytes.resize(10); }, "shorter than the header" },
        { "the signature", [](auto& bytes) { bytes[3] = std::byte{ 'X' }; }, "isn't a pack file" },
        { "version 2", [](auto& bytes) { set<std::uint8_t>(bytes, 4, 2); }, "format version 2" },
        { "a page size without room", [](auto& bytes) { set<std::uint32_t>(bytes, 5, 12); }, "leaves no room" },
        { "a page smaller than a record", [](auto& bytes) { set<std::uint32_t>(bytes, 5, 20); }, "don't fit a page" },
        { "a cut-off descriptor", [](auto& bytes) { bytes.resize(30); }, "is cut off" },
        { "no fields", [](auto& bytes) { set<std::uint8_t>(bytes, 18, 0); }, "has no fields" },
        { "an unknown data type", [](auto& bytes) { set<std::uint8_t>(bytes, 24, 12); }, "unknown data type 12" },
        { "a size that isn't its type's", [](auto& bytes) { set<std::uint8_t>(bytes, 23, 2); }, "uint8 of 2 bytes" },
        { "fields that aren't packed", [](auto& bytes) { set<std::uint8_t>(bytes, 22, 9); }, "at offset 9, not 8" },
        { "field 0 not the timestamp",
          [](auto& bytes) { set<std::uint8_t>(bytes, 21, 9); },
          "isn't the int64 timestamp" },
        { "a byte too many", [](auto& bytes) { bytes.push_back(std::byte{ 0 }); }, "pages of 64 bytes take" },
        { "a byte too few", [](auto& bytes) { bytes.pop_back(); }, "pages of 64 bytes take" },
        { "a page count too large", [](auto& bytes) { set<std::uint32_t>(bytes, 9, 6); }, "pages of 64 bytes take" },
        { "pages the streams don't use",
          [](auto& bytes)
          {
              set<std::uint32_t>(bytes, 9, 6);
              bytes.resize(bytes.size() + small_page_size);
          },
          "its streams take 5 pages; the header says 6" },
        { "a stream out of order", [](auto& bytes) { set<std::uint32_t>(bytes, 36, 4); }, "starts at page 4, not 3" },
        { "a previous link", [](auto& bytes) { set<std::uint32_t>(bytes, page_offset(1), 5); }, "links to pages 5" },
        { "a next link", [](auto& bytes) { set<std::uint32_t>(bytes, page_offset(0) + 4, 2); }, "links to pages" },
        { "an empty page", [](auto& bytes) { set<std::uint32_t>(bytes, page_offset(2) + 8, 0); }, "has 0 records" },
        { "too many records",
          [](auto& bytes) { set<std::uint32_t>(bytes, page_offset(2) + 8, 6); },
          "a page holds 1 to 5" },
        { "a page that isn't full",
          [](auto& bytes) { set<std::uint32_t>(bytes, page_offset(0) + 8, 4); },
          "isn't the stream's last" },
        { "a timestamp that doesn't increase",
          [](auto& bytes) { set<std::int64_t>(bytes, page_offset(0) + 12 + 2 * 9, 110); },
          "don't increase at record 2: 110 after 110" },
        { "a timestamp that doesn't increase across pages",
          [](auto& bytes) { set<std::int64_t>(bytes, page_offset(1) + 12, 130); },
          "don't increase at record 5" },
    };
    for (const malformed& test : cases)
    {
        DYNAMIC_SECTION(test.name)
        {
            std::vector<std::byte> bytes = small_pack();
            test.change(bytes);
            const result<pack_file> file = pack_file::from_bytes(std::move(bytes), "broken.avs");
            REQUIRE_FALSE(file.has_value());
            CHECK(is_error(file.error(), dataset_error_kind::pack_invalid));
            CHECK_THAT(file.error().message, ContainsSubstring("broken.avs") && ContainsSubstring(test.message));
        }
    }
}
