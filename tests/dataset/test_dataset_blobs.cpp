// Variable-size records (docs/tasks/16-geo-and-world-assets.md §16.8): the straight drive's camera images and lidar
// sweeps read asynchronously from their blob files; a sweep with intensity, ring and time offset decodes with the
// channels in bit order, and one without channels decodes too; a truncated or malformed blob file, an index that
// doesn't match it, and a malformed sweep are blob_invalid.

#include "dataset_test_support.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/dataset/blob_reader.h"
#include "avis/dataset/error.h"
#include "avis/dataset/pack_file.h"
#include "avis/dataset/stream_reader.h"
#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::dataset;
using namespace avis::tests::dataset;
using Catch::Matchers::ContainsSubstring;

namespace
{
    constexpr std::array<std::uint8_t, 8> png_signature{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };

    class blob_fixture : public avis::tests::runtime_fixture
    {
    protected:
        static pack_file open_index(const std::filesystem::path& path)
        {
            result<pack_file> file = pack_file::open(path);
            REQUIRE(file.has_value());
            return std::move(*file);
        }

        static blob_reader open_blobs(const pack_file& index, const std::filesystem::path& blob)
        {
            result<blob_reader> reader = blob_reader::open(index, blob);
            REQUIRE(reader.has_value());
            return std::move(*reader);
        }

        static std::vector<std::byte> require_payload(const blob_reader& reader, const std::size_t index)
        {
            result<std::vector<std::byte>> payload = threading::sync_wait_result(reader.read(index));
            REQUIRE(payload.has_value());
            return std::move(*payload);
        }
    };

    // An index pack file of blob_index_records at these offsets and sizes, one per frame
    pack_file index_of(const std::vector<std::pair<std::uint64_t, std::uint32_t>>& entries)
    {
        test_stream stream{ .types = { data_type::int64, data_type::uint64, data_type::uint32 }, .records = {} };
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            byte_writer record;
            record.put(frame_timestamp(index)).put(entries[index].first).put(entries[index].second);
            stream.records.push_back(std::move(record.bytes()));
        }
        result<pack_file> file = pack_file::from_bytes(pack_bytes({ stream }, 256), "index.avs");
        REQUIRE(file.has_value());
        return std::move(*file);
    }

    // A blob file holding these payloads
    std::vector<std::byte> blob_of(const std::vector<std::vector<std::byte>>& payloads)
    {
        byte_writer writer;
        writer.put_text("AVBL").put<std::uint32_t>(1).put<std::uint64_t>(payloads.size());
        for (const auto& payload : payloads)
        {
            writer.put_bytes(payload);
        }
        return std::move(writer.bytes());
    }

    std::vector<std::byte> payload_of(const std::size_t size, const std::uint8_t value)
    {
        return std::vector<std::byte>(size, std::byte{ value });
    }

    // A sweep's payload as LidarSweep.encode writes it
    std::vector<std::byte> sweep_payload(
        const std::vector<std::array<float, 3>>& positions,
        const std::uint8_t channels,
        const std::vector<float>& intensity = {},
        const std::vector<std::uint8_t>& ring = {},
        const std::vector<std::int32_t>& time_offset = {})
    {
        byte_writer writer;
        writer.put(static_cast<std::uint32_t>(positions.size())).put(channels);
        for (const auto& position : positions)
        {
            writer.put(position[0]).put(position[1]).put(position[2]);
        }
        for (const float value : intensity)
        {
            writer.put(value);
        }
        for (const std::uint8_t value : ring)
        {
            writer.put(value);
        }
        for (const std::int32_t value : time_offset)
        {
            writer.put(value);
        }
        return std::move(writer.bytes());
    }
} // namespace

TEST_CASE_METHOD(blob_fixture, "the straight drive's camera images read from their blob file", "[dataset]")
{
    const pack_file index = open_index(fixture_directory() / "image_00.avs");
    const blob_reader images = open_blobs(index, fixture_directory() / "image_00.avd");
    REQUIRE(images.size() == frame_count);
    CHECK(images.path().filename() == "image_00.avd");

    std::uint64_t total = 0;
    for (std::size_t frame = 0; frame < frame_count; ++frame)
    {
        const blob_entry& entry = images.entries()[frame];
        CHECK(entry.timestamp_ns == frame_timestamp(frame));
        CHECK(entry.offset == blob_header_size + total);
        total += entry.size;

        // The source's encoded image, unchanged: a PNG
        const std::vector<std::byte> payload = require_payload(images, frame);
        REQUIRE(payload.size() == entry.size);
        REQUIRE(payload.size() > png_signature.size());
        for (std::size_t byte = 0; byte < png_signature.size(); ++byte)
        {
            CHECK(payload[byte] == std::byte{ png_signature[byte] });
        }
    }
    CHECK(blob_header_size + total == std::filesystem::file_size(fixture_directory() / "image_00.avd"));

    CHECK(images.find(frame_timestamp(4) + 1) == 4);
    CHECK_FALSE(images.find(time_base_ns - 1).has_value());

    SECTION("an index past the end is record_out_of_range")
    {
        const result<std::vector<std::byte>> past = threading::sync_wait_result(images.read(frame_count));
        REQUIRE_FALSE(past.has_value());
        CHECK(is_error(past.error(), dataset_error_kind::record_out_of_range));
    }

    SECTION("reads run concurrently")
    {
        auto both = stdexec::when_all(images.read(0), images.read(frame_count - 1));
        const auto outcome = threading::sync_wait_result(std::move(both));
        REQUIRE(outcome.has_value());
        CHECK(std::get<0>(*outcome).size() == images.entries()[0].size);
        CHECK(std::get<1>(*outcome).size() == images.entries()[frame_count - 1].size);
    }
}

TEST_CASE_METHOD(blob_fixture, "the straight drive's lidar sweeps decode with their channels in bit order", "[dataset]")
{
    const pack_file index = open_index(fixture_directory() / "velodyne.avs");
    const blob_reader sweeps = open_blobs(index, fixture_directory() / "velodyne.avd");
    REQUIRE(sweeps.size() == frame_count);

    for (const std::size_t frame : { std::size_t{ 0 }, std::size_t{ 5 }, frame_count - 1 })
    {
        CAPTURE(frame);
        CHECK(sweeps.entries()[frame].timestamp_ns == frame_timestamp(frame) + lidar_offset_ns);
        const result<lidar_sweep> sweep = decode_lidar_sweep(require_payload(sweeps, frame));
        REQUIRE(sweep.has_value());
        CHECK(sweep->channels == (lidar_intensity | lidar_ring | lidar_time_offset));
        CHECK(sweep->has(lidar_intensity));
        CHECK(sweep->has(lidar_ring));
        CHECK(sweep->has(lidar_time_offset));
        REQUIRE(sweep->point_count() == lidar_rings * lidar_columns);
        REQUIRE(sweep->intensity.size() == sweep->point_count());
        REQUIRE(sweep->ring.size() == sweep->point_count());
        REQUIRE(sweep->time_offset_ns.size() == sweep->point_count());

        // A wall 25 m ahead of the start, the vehicle 1 m closer each frame; point r · 16 + c is ring r, column c
        const double vehicle_x = static_cast<double>(frame) * 10.0 * 100'000'000 / 1e9;
        for (std::size_t ring = 0; ring < lidar_rings; ++ring)
        {
            for (std::size_t column = 0; column < lidar_columns; ++column)
            {
                const std::size_t point = ring * lidar_columns + column;
                CHECK(
                    sweep->positions[point] ==
                    Eigen::Vector3f{ static_cast<float>(25.0 - vehicle_x),
                                     static_cast<float>(-4.0 + 0.5 * static_cast<double>(column)),
                                     static_cast<float>(-1.0 + 0.5 * static_cast<double>(ring)) });
                CHECK(sweep->intensity[point] == static_cast<float>(static_cast<double>(column + 1) / 16.0));
                CHECK(sweep->ring[point] == ring);
                CHECK(sweep->time_offset_ns[point] == static_cast<std::int32_t>(column) * 6'250'000);
            }
        }
    }
}

TEST_CASE("lidar sweeps decode with any channels, and malformed ones are blob_invalid", "[dataset][unit]")
{
    const std::vector<std::array<float, 3>> positions{ { 1.0F, 2.0F, 3.0F }, { -4.0F, 5.5F, 0.25F } };

    SECTION("without channels")
    {
        const result<lidar_sweep> sweep = decode_lidar_sweep(sweep_payload(positions, 0));
        REQUIRE(sweep.has_value());
        CHECK(sweep->channels == 0);
        REQUIRE(sweep->point_count() == 2);
        CHECK(sweep->positions[1] == Eigen::Vector3f{ -4.0F, 5.5F, 0.25F });
        CHECK(sweep->intensity.empty());
        CHECK(sweep->ring.empty());
        CHECK(sweep->time_offset_ns.empty());
    }

    SECTION("ring and time offset without intensity: the blocks follow in bit order")
    {
        const result<lidar_sweep> sweep =
            decode_lidar_sweep(sweep_payload(positions, lidar_ring | lidar_time_offset, {}, { 7, 9 }, { -5, 123'456 }));
        REQUIRE(sweep.has_value());
        CHECK_FALSE(sweep->has(lidar_intensity));
        CHECK(sweep->ring == std::vector<std::uint8_t>{ 7, 9 });
        CHECK(sweep->time_offset_ns == std::vector<std::int32_t>{ -5, 123'456 });
    }

    SECTION("intensity alone")
    {
        const result<lidar_sweep> sweep = decode_lidar_sweep(sweep_payload(positions, lidar_intensity, { 0.5F, 1.0F }));
        REQUIRE(sweep.has_value());
        CHECK(sweep->intensity == std::vector<float>{ 0.5F, 1.0F });
        CHECK(sweep->ring.empty());
    }

    SECTION("no points")
    {
        const result<lidar_sweep> sweep = decode_lidar_sweep(sweep_payload({}, lidar_intensity));
        REQUIRE(sweep.has_value());
        CHECK(sweep->point_count() == 0);
        CHECK(sweep->has(lidar_intensity));
    }

    SECTION("malformed")
    {
        std::vector<std::byte> payload = sweep_payload(positions, lidar_intensity, { 0.5F, 1.0F });

        std::vector<std::byte> shorter = payload;
        shorter.pop_back();
        std::vector<std::byte> longer = payload;
        longer.push_back(std::byte{ 0 });
        std::vector<std::byte> unknown = payload;
        unknown[4] = std::byte{ 0x09 };
        std::vector<std::byte> missing_channel = payload;
        missing_channel[4] = std::byte{ lidar_intensity | lidar_ring };
        const std::vector<std::byte> header_only(4);

        for (const auto& [name, bytes, message] : {
                 std::tuple{ "shorter", shorter, "takes 37 bytes, not 36" },
                 std::tuple{ "longer", longer, "takes 37 bytes, not 38" },
                 std::tuple{ "unknown channel bits", unknown, "unknown channel bits: 0x09" },
                 std::tuple{ "a channel without its block", missing_channel, "takes 39 bytes, not 37" },
                 std::tuple{ "shorter than the header", header_only, "shorter than its header" },
             })
        {
            CAPTURE(name);
            const result<lidar_sweep> sweep = decode_lidar_sweep(bytes);
            REQUIRE_FALSE(sweep.has_value());
            CHECK(is_error(sweep.error(), dataset_error_kind::blob_invalid));
            CHECK_THAT(sweep.error().message, ContainsSubstring(message));
        }
    }
}

TEST_CASE_METHOD(blob_fixture, "a truncated or malformed blob file is blob_invalid", "[dataset]")
{
    const avis::tests::temporary_directory directory;

    SECTION("the fixture's sweeps, one byte short")
    {
        std::vector<std::byte> blob = read_bytes(fixture_directory() / "velodyne.avd");
        blob.pop_back();
        write_bytes(directory.path() / "velodyne.avd", blob);
        const pack_file index = open_index(fixture_directory() / "velodyne.avs");
        const result<blob_reader> reader = blob_reader::open(index, directory.path() / "velodyne.avd");
        REQUIRE_FALSE(reader.has_value());
        CHECK(is_error(reader.error(), dataset_error_kind::blob_invalid));
        CHECK_THAT(reader.error().message, ContainsSubstring("velodyne.avd") && ContainsSubstring("truncated"));
    }

    SECTION("an index and a blob file that don't match")
    {
        const std::vector<std::vector<std::byte>> payloads{ payload_of(5, 1), payload_of(0, 0), payload_of(3, 2) };
        const std::vector<std::byte> blob = blob_of(payloads);
        const pack_file index = index_of({ { 16, 5 }, { 21, 0 }, { 21, 3 } });

        struct malformed
        {
            const char* name;
            std::function<void(std::vector<std::byte>&)> change;
            const char* message;
        };
        const std::vector<malformed> cases{
            { "an empty file", [](auto& bytes) { bytes.clear(); }, "shorter than the header" },
            { "the signature", [](auto& bytes) { bytes[0] = std::byte{ 'X' }; }, "isn't a blob file" },
            { "version 2", [](auto& bytes) { bytes[4] = std::byte{ 2 }; }, "format version 2" },
            { "a payload count", [](auto& bytes) { bytes[8] = std::byte{ 4 }; }, "holds 4 payloads" },
            { "a byte too many",
              [](auto& bytes) { bytes.push_back(std::byte{ 0 }); },
              "has 25 bytes; its header and payloads take 24" },
            { "a byte too few", [](auto& bytes) { bytes.pop_back(); }, "(the file is truncated)" },
        };
        for (const malformed& test : cases)
        {
            DYNAMIC_SECTION(test.name)
            {
                std::vector<std::byte> bytes = blob;
                test.change(bytes);
                write_bytes(directory.path() / "broken.avd", bytes);
                const result<blob_reader> reader = blob_reader::open(index, directory.path() / "broken.avd");
                REQUIRE_FALSE(reader.has_value());
                CHECK(is_error(reader.error(), dataset_error_kind::blob_invalid));
                CHECK_THAT(reader.error().message, ContainsSubstring("broken.avd") && ContainsSubstring(test.message));
            }
        }

        SECTION("the payloads as written read back, the empty one too")
        {
            write_bytes(directory.path() / "good.avd", blob);
            const blob_reader reader = open_blobs(index, directory.path() / "good.avd");
            CHECK(require_payload(reader, 0) == payloads[0]);
            CHECK(require_payload(reader, 1).empty());
            CHECK(require_payload(reader, 2) == payloads[2]);
        }

        SECTION("offsets that aren't back to back")
        {
            write_bytes(directory.path() / "gap.avd", blob);
            const pack_file gap = index_of({ { 16, 5 }, { 22, 0 }, { 22, 2 } });
            const result<blob_reader> reader = blob_reader::open(gap, directory.path() / "gap.avd");
            REQUIRE_FALSE(reader.has_value());
            CHECK(is_error(reader.error(), dataset_error_kind::blob_invalid));
            CHECK_THAT(reader.error().message, ContainsSubstring("record 1 is at offset 22, not 21"));
        }
    }

    SECTION("a stream that isn't an index is stream_layout_mismatch")
    {
        const pack_file frames = open_index(fixture_directory() / "frames.avs");
        const result<blob_reader> reader = blob_reader::open(frames, fixture_directory() / "image_00.avd");
        REQUIRE_FALSE(reader.has_value());
        CHECK(is_error(reader.error(), dataset_error_kind::stream_layout_mismatch));
        CHECK(is_error(
            blob_reader::open(frames, fixture_directory() / "image_00.avd", 1).error(),
            dataset_error_kind::record_out_of_range));
    }

    SECTION("a missing blob file is an io error")
    {
        const pack_file index = open_index(fixture_directory() / "image_00.avs");
        const result<blob_reader> reader = blob_reader::open(index, directory.path() / "missing.avd");
        REQUIRE_FALSE(reader.has_value());
        CHECK(reader.error().domain == error_domain::io);
    }
}
