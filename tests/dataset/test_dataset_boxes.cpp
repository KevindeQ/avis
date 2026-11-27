// Box files (docs/tasks/16-geo-and-world-assets.md §16.8): the straight drive's parked and driving cars read back with
// their ids, poses, corners and per-frame instances; in memory, every malformed header, object, frame and instance is
// pack_invalid.

#include "dataset_test_support.h"

#include "avis/dataset/box_reader.h"
#include "avis/dataset/error.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::dataset;
using namespace avis::tests::dataset;
using Catch::Matchers::ContainsSubstring;

namespace
{
    constexpr std::uint8_t car_class = 40;
    constexpr std::uint16_t kitti360_car_label = 26;
    constexpr float sqrt_half = 0.7071067811865476F;

    // Each corner is the center plus the rotated half extent with the signs of its bits
    void check_corners(const box_object& object)
    {
        const Eigen::Matrix3d rotation = object.pose.rotation.cast<double>().toRotationMatrix();
        const Eigen::Vector3d half = object.pose.extent.cast<double>() / 2.0;
        for (std::size_t corner = 0; corner < 8; ++corner)
        {
            const Eigen::Vector3d signs{ (corner & 1) != 0 ? 1.0 : -1.0,
                                         (corner & 2) != 0 ? 1.0 : -1.0,
                                         (corner & 4) != 0 ? 1.0 : -1.0 };
            const Eigen::Vector3d expected = object.pose.center + rotation * signs.cwiseProduct(half);
            CHECK((object.corners[corner] - expected).norm() < 1e-6);
        }
    }

    struct test_box
    {
        std::uint32_t id = 0;
        bool dynamic = false;
        Eigen::Vector3d center = Eigen::Vector3d::Zero();
    };

    struct test_frame
    {
        std::int64_t timestamp_ns = 0;
        std::vector<test_box> instances;
    };

    void put_pose(byte_writer& writer, const Eigen::Vector3d& center)
    {
        writer.put(center.x()).put(center.y()).put(center.z());
        writer.put(2.0F).put(1.0F).put(1.5F);
        writer.put(1.0F).put(0.0F).put(0.0F).put(0.0F);
    }

    // The box file format_boxes.py writes
    std::vector<std::byte> box_bytes(const std::vector<test_box>& objects, const std::vector<test_frame>& frames)
    {
        std::uint64_t instance_count = 0;
        for (const test_frame& frame : frames)
        {
            instance_count += frame.instances.size();
        }
        byte_writer writer;
        writer.put_text("AVBX").put<std::uint32_t>(1).put(static_cast<std::uint32_t>(objects.size()));
        writer.put(static_cast<std::uint32_t>(frames.size())).put(instance_count);
        for (const test_box& object : objects)
        {
            writer.put(object.id).put<std::uint8_t>(car_class).put<std::uint8_t>(object.dynamic ? 1 : 0);
            writer.put<std::uint16_t>(kitti360_car_label).put<std::uint32_t>(26'000 + object.id);
            put_pose(writer, object.center);
            for (std::size_t corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d point = object.center + Eigen::Vector3d{ (corner & 1) != 0 ? 1.0 : -1.0,
                                                                               (corner & 2) != 0 ? 0.5 : -0.5,
                                                                               (corner & 4) != 0 ? 0.75 : -0.75 };
                writer.put(point.x()).put(point.y()).put(point.z());
            }
        }
        std::uint32_t first = 0;
        for (const test_frame& frame : frames)
        {
            writer.put(frame.timestamp_ns).put(first).put(static_cast<std::uint32_t>(frame.instances.size()));
            first += static_cast<std::uint32_t>(frame.instances.size());
        }
        for (const test_frame& frame : frames)
        {
            for (const test_box& instance : frame.instances)
            {
                writer.put(instance.id);
                put_pose(writer, instance.center);
            }
        }
        return std::move(writer.bytes());
    }

    // Three objects (1 static, 2 and 5 dynamic), two frames: 2 and 5, then 5
    std::vector<std::byte> small_boxes()
    {
        return box_bytes(
            { { 1, false, { 1.0, 2.0, 0.5 } }, { 2, true, { 3.0, 0.0, 0.5 } }, { 5, true, { -3.0, 1.0, 0.5 } } },
            { { 100, { { 2, true, { 3.0, 0.0, 0.5 } }, { 5, true, { -3.0, 1.0, 0.5 } } } },
              { 200, { { 5, true, { -2.0, 1.0, 0.5 } } } } });
    }

    constexpr std::size_t object_offset(const std::size_t object)
    {
        return box_header_size + object * box_object_size;
    }

    constexpr std::size_t frame_offset(const std::size_t frame)
    {
        return object_offset(3) + frame * box_frame_size;
    }

    constexpr std::size_t instance_offset(const std::size_t instance)
    {
        return frame_offset(2) + instance * box_instance_size;
    }

    template<typename T>
    void set(std::vector<std::byte>& bytes, const std::size_t offset, const T value)
    {
        std::memcpy(bytes.data() + offset, &value, sizeof(T));
    }
} // namespace

TEST_CASE("the straight drive's boxes read back", "[dataset]")
{
    const result<box_file> boxes = read_boxes(fixture_directory() / "boxes.avb");
    REQUIRE(boxes.has_value());
    REQUIRE(boxes->objects.size() == 2);
    REQUIRE(boxes->frames.size() == frame_count);
    REQUIRE(boxes->instances.size() == frame_count);

    const box_object* parked = boxes->find_object(1);
    REQUIRE(parked != nullptr);
    CHECK(parked->class_id == car_class);
    CHECK_FALSE(parked->dynamic);
    CHECK(parked->semantic_id == kitti360_car_label);
    CHECK(parked->instance_id == 26001);
    CHECK(parked->pose.center == Eigen::Vector3d{ 12.0, 3.5, 0.8 });
    CHECK(parked->pose.extent == Eigen::Vector3f{ 4.5F, 1.9F, 1.6F });
    CHECK(parked->pose.rotation.w() == sqrt_half);
    CHECK(parked->pose.rotation.z() == sqrt_half);
    CHECK(parked->pose.rotation.x() == 0.0F);
    check_corners(*parked);
    // A quarter turn about z: the corner at −x, −y, −z of the box is at +x, −y in the source frame
    CHECK((parked->corners[0] - Eigen::Vector3d{ 12.95, 1.25, 0.0 }).norm() < 1e-9);

    const box_object* driving = boxes->find_object(2);
    REQUIRE(driving != nullptr);
    CHECK(driving->dynamic);
    CHECK(driving->instance_id == 26002);
    CHECK(driving->pose.center == Eigen::Vector3d{ 8.0, 0.0, 0.8 }); // its first instance's
    CHECK(driving->pose.rotation.w() == 1.0F);
    check_corners(*driving);
    CHECK(boxes->find_object(3) == nullptr);

    for (std::size_t frame = 0; frame < frame_count; ++frame)
    {
        CHECK(boxes->frames[frame].timestamp_ns == frame_timestamp(frame));
        const std::span<const box_instance> instances = boxes->instances_of(frame);
        REQUIRE(instances.size() == 1);
        CHECK(instances[0].object_id == 2);
        CHECK(instances[0].pose.center == Eigen::Vector3d{ 8.0 + static_cast<double>(frame), 0.0, 0.8 });
        CHECK(instances[0].pose.extent == Eigen::Vector3f{ 4.5F, 1.9F, 1.6F });
    }
}

TEST_CASE("box files read in memory, and malformed ones are pack_invalid", "[dataset][unit]")
{
    const result<box_file> small = read_boxes(small_boxes(), "small.avb");
    REQUIRE(small.has_value());
    CHECK(small->objects.size() == 3);
    REQUIRE(small->instances_of(0).size() == 2);
    CHECK(small->instances_of(0)[1].object_id == 5);
    REQUIRE(small->instances_of(1).size() == 1);
    CHECK(small->instances_of(1)[0].pose.center == Eigen::Vector3d{ -2.0, 1.0, 0.5 });
    CHECK(small->find_object(5)->instance_id == 26005);

    const result<box_file> empty = read_boxes(box_bytes({}, {}), "empty.avb");
    REQUIRE(empty.has_value());
    CHECK(empty->objects.empty());

    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    struct malformed
    {
        const char* name;
        std::function<void(std::vector<std::byte>&)> change;
        const char* message;
    };
    const std::vector<malformed> cases{
        { "shorter than the header", [](auto& bytes) { bytes.resize(20); }, "shorter than the header" },
        { "the signature", [](auto& bytes) { bytes[3] = std::byte{ 'Y' }; }, "isn't a box file" },
        { "version 2", [](auto& bytes) { set<std::uint32_t>(bytes, 4, 2); }, "format version 2" },
        { "a byte too many",
          [](auto& bytes) { bytes.push_back(std::byte{ 0 }); },
          "3 objects, 2 frames and 3 instances take" },
        { "an object count", [](auto& bytes) { set<std::uint32_t>(bytes, 8, 4); }, "4 objects" },
        { "an instance count that can't fit",
          [](auto& bytes) { set<std::uint64_t>(bytes, 16, std::numeric_limits<std::uint64_t>::max()); },
          "too few for" },
        { "ids out of order", [](auto& bytes) { set<std::uint32_t>(bytes, object_offset(2), 2); }, "has id 2 after 2" },
        { "dynamic that isn't 0 or 1",
          [](auto& bytes) { set<std::uint8_t>(bytes, object_offset(1) + 5, 2); },
          "dynamic = 2" },
        { "a center that isn't finite",
          [nan](auto& bytes) { set<double>(bytes, object_offset(0) + 12, nan); },
          "object 1 has a value that isn't finite" },
        { "a corner that isn't finite",
          [nan](auto& bytes) { set<double>(bytes, object_offset(0) + 64 + 7 * 24 + 16, nan); },
          "object 1 has a value that isn't finite" },
        { "an extent below zero",
          [](auto& bytes) { set<float>(bytes, object_offset(1) + 40, -1.0F); },
          "object 2 has an extent below zero" },
        { "timestamps that don't increase",
          [](auto& bytes) { set<std::int64_t>(bytes, frame_offset(1), 100); },
          "frame 1 has timestamp 100 after 100" },
        { "an instance range with a gap",
          [](auto& bytes) { set<std::uint32_t>(bytes, frame_offset(1) + 8, 3); },
          "frame 1 starts at instance 3, not 2" },
        { "frames that hold fewer instances than the header",
          [](auto& bytes) { set<std::uint32_t>(bytes, frame_offset(1) + 12, 0); },
          "its frames hold 2 instances; the header says 3" },
        { "instances out of order",
          [](auto& bytes) { set<std::uint32_t>(bytes, instance_offset(1), 2); },
          "frame 0 has object 2 after 2" },
        { "an instance of a static object",
          [](auto& bytes) { set<std::uint32_t>(bytes, instance_offset(2), 1); },
          "frame 1 has an instance of object 1, which isn't a dynamic object" },
        { "an instance of an unknown object",
          [](auto& bytes) { set<std::uint32_t>(bytes, instance_offset(2), 9); },
          "an instance of object 9" },
        { "an instance that isn't finite",
          [nan](auto& bytes) { set<double>(bytes, instance_offset(0) + 4, nan); },
          "frame 0 has an instance of object 2 with a value that isn't finite" },
    };
    for (const malformed& test : cases)
    {
        DYNAMIC_SECTION(test.name)
        {
            std::vector<std::byte> bytes = small_boxes();
            test.change(bytes);
            const result<box_file> boxes = read_boxes(bytes, "broken.avb");
            REQUIRE_FALSE(boxes.has_value());
            CHECK(is_error(boxes.error(), dataset_error_kind::pack_invalid));
            CHECK_THAT(boxes.error().message, ContainsSubstring("broken.avb") && ContainsSubstring(test.message));
        }
    }

    SECTION("a missing file is an io error")
    {
        const result<box_file> missing = read_boxes(fixture_directory() / "missing.avb");
        REQUIRE_FALSE(missing.has_value());
        CHECK(missing.error().domain == error_domain::io);
    }
}
