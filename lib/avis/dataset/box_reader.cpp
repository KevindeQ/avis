#include "avis/dataset/box_reader.h"

#include "little_endian.h"

#include "avis/dataset/error.h"
#include "avis/io/mapped_file.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <string>
#include <utility>

namespace avis::dataset
{
    namespace
    {
        using detail::byte_cursor;
        using detail::load;

        box_pose read_pose(byte_cursor& cursor) noexcept
        {
            box_pose pose;
            for (Eigen::Index axis = 0; axis < 3; ++axis)
            {
                pose.center[axis] = cursor.next<double>();
            }
            for (Eigen::Index axis = 0; axis < 3; ++axis)
            {
                pose.extent[axis] = cursor.next<float>();
            }
            const float w = cursor.next<float>();
            const float x = cursor.next<float>();
            const float y = cursor.next<float>();
            const float z = cursor.next<float>();
            pose.rotation = Eigen::Quaternionf{ w, x, y, z };
            return pose;
        }

        bool finite(const box_pose& pose) noexcept
        {
            return pose.center.allFinite() && pose.extent.allFinite() && pose.rotation.coeffs().allFinite();
        }
    } // namespace

    const box_object* box_file::find_object(const std::uint32_t object_id) const noexcept
    {
        const auto found = std::ranges::lower_bound(objects, object_id, {}, &box_object::object_id);
        return found != objects.end() && found->object_id == object_id ? &*found : nullptr;
    }

    std::span<const box_instance> box_file::instances_of(const std::size_t frame) const noexcept
    {
        return std::span{ instances }.subspan(frames[frame].first_instance, frames[frame].count);
    }

    result<box_file> read_boxes(const std::span<const std::byte> bytes, const std::string_view source)
    {
        const auto invalid = [source](const std::string_view message)
        {
            return std::unexpected(
                make_error(dataset_error_kind::pack_invalid, std::format("{}: {}", source, message)));
        };

        if (bytes.size() < box_header_size)
        {
            return invalid(std::format("{} bytes are shorter than the header", bytes.size()));
        }
        if (std::memcmp(bytes.data(), box_signature.data(), box_signature.size()) != 0)
        {
            return invalid("isn't a box file (no \"AVBX\" signature)");
        }
        const auto version = load<std::uint32_t>(bytes, 4);
        if (version != box_format_version)
        {
            return invalid(std::format("has format version {}; this build reads {}", version, box_format_version));
        }
        const auto object_count = std::uint64_t{ load<std::uint32_t>(bytes, 8) };
        const auto frame_count = std::uint64_t{ load<std::uint32_t>(bytes, 12) };
        const auto instance_count = load<std::uint64_t>(bytes, 16);
        // An instance count this large can't be a file's: refuse it before the sum overflows
        if (instance_count > bytes.size() / box_instance_size)
        {
            return invalid(std::format("has {} bytes, too few for {} instances", bytes.size(), instance_count));
        }
        const std::uint64_t expected = box_header_size + object_count * box_object_size + frame_count * box_frame_size +
                                       instance_count * box_instance_size;
        if (bytes.size() != expected)
        {
            return invalid(
                std::format(
                    "has {} bytes; {} objects, {} frames and {} instances take {}",
                    bytes.size(),
                    object_count,
                    frame_count,
                    instance_count,
                    expected));
        }

        box_file file;
        byte_cursor cursor{ bytes, box_header_size };
        file.objects.resize(object_count);
        for (std::size_t index = 0; index < file.objects.size(); ++index)
        {
            box_object& object = file.objects[index];
            object.object_id = cursor.next<std::uint32_t>();
            object.class_id = cursor.next<std::uint8_t>();
            const auto dynamic = cursor.next<std::uint8_t>();
            object.semantic_id = cursor.next<std::uint16_t>();
            object.instance_id = cursor.next<std::uint32_t>();
            object.pose = read_pose(cursor);
            for (Eigen::Vector3d& corner : object.corners)
            {
                for (Eigen::Index axis = 0; axis < 3; ++axis)
                {
                    corner[axis] = cursor.next<double>();
                }
            }

            if (index > 0 && object.object_id <= file.objects[index - 1].object_id)
            {
                return invalid(
                    std::format(
                        "object {} has id {} after {}; ids increase",
                        index,
                        object.object_id,
                        file.objects[index - 1].object_id));
            }
            if (dynamic > 1)
            {
                return invalid(std::format("object {} has dynamic = {}; it's 0 or 1", object.object_id, dynamic));
            }
            object.dynamic = dynamic == 1;
            if (!finite(object.pose) ||
                !std::ranges::all_of(object.corners, [](const Eigen::Vector3d& corner) { return corner.allFinite(); }))
            {
                return invalid(std::format("object {} has a value that isn't finite", object.object_id));
            }
            if ((object.pose.extent.array() < 0.0F).any())
            {
                return invalid(std::format("object {} has an extent below zero", object.object_id));
            }
        }

        file.frames.resize(frame_count);
        std::uint64_t next_instance = 0;
        for (std::size_t index = 0; index < file.frames.size(); ++index)
        {
            box_frame& frame = file.frames[index];
            frame.timestamp_ns = cursor.next<std::int64_t>();
            frame.first_instance = cursor.next<std::uint32_t>();
            frame.count = cursor.next<std::uint32_t>();
            if (index > 0 && frame.timestamp_ns <= file.frames[index - 1].timestamp_ns)
            {
                return invalid(
                    std::format(
                        "frame {} has timestamp {} after {}; timestamps increase",
                        index,
                        frame.timestamp_ns,
                        file.frames[index - 1].timestamp_ns));
            }
            if (frame.first_instance != next_instance)
            {
                return invalid(
                    std::format(
                        "frame {} starts at instance {}, not {} after the frames before it",
                        index,
                        frame.first_instance,
                        next_instance));
            }
            next_instance += frame.count;
        }
        if (next_instance != instance_count)
        {
            return invalid(
                std::format("its frames hold {} instances; the header says {}", next_instance, instance_count));
        }

        file.instances.resize(instance_count);
        for (box_instance& instance : file.instances)
        {
            instance.object_id = cursor.next<std::uint32_t>();
            instance.pose = read_pose(cursor);
        }
        for (std::size_t frame = 0; frame < file.frames.size(); ++frame)
        {
            const std::span<const box_instance> instances = file.instances_of(frame);
            for (std::size_t index = 0; index < instances.size(); ++index)
            {
                const box_instance& instance = instances[index];
                if (index > 0 && instance.object_id <= instances[index - 1].object_id)
                {
                    return invalid(
                        std::format(
                            "frame {} has object {} after {}; a frame's instances are in object id order",
                            frame,
                            instance.object_id,
                            instances[index - 1].object_id));
                }
                const box_object* object = file.find_object(instance.object_id);
                if (object == nullptr || !object->dynamic)
                {
                    return invalid(
                        std::format(
                            "frame {} has an instance of object {}, which isn't a dynamic object",
                            frame,
                            instance.object_id));
                }
                if (!finite(instance.pose) || (instance.pose.extent.array() < 0.0F).any())
                {
                    return invalid(
                        std::format(
                            "frame {} has an instance of object {} with a value that isn't finite or an extent below "
                            "zero",
                            frame,
                            instance.object_id));
                }
            }
        }
        return file;
    }

    result<box_file> read_boxes(const std::filesystem::path& path)
    {
        result<io::mapped_file> mapping = io::mapped_file::open(path);
        if (!mapping)
        {
            return std::unexpected(std::move(mapping.error()));
        }
        return read_boxes(mapping->bytes(), path.filename().string());
    }
} // namespace avis::dataset
