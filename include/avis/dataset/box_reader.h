#ifndef AVIS_DATASET_BOX_READER_H
#define AVIS_DATASET_BOX_READER_H

// The box file (.avb) of a sequence pack (docs/design/04-scenario-and-dataset.md §4.3; the Python writer is
// tools/data-trace/src/data_trace/formats/format_boxes.py): the provided 3D boxes in the source frame, every object
// with its class and source ids, and the dynamic objects' instances per frame. The conversion uses the object ids as
// actors' track ids.

#include "avis/error.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace avis::dataset
{
    inline constexpr std::array<char, 4> box_signature{ 'A', 'V', 'B', 'X' };
    inline constexpr std::uint32_t box_format_version = 1;
    inline constexpr std::size_t box_header_size = 24;
    inline constexpr std::size_t box_object_size = 256;
    inline constexpr std::size_t box_frame_size = 16;
    inline constexpr std::size_t box_instance_size = 56;

    // A box in the source frame
    struct box_pose
    {
        Eigen::Vector3d center = Eigen::Vector3d::Zero();
        Eigen::Vector3f extent = Eigen::Vector3f::Zero(); // the full size along the box's own x, y and z
        Eigen::Quaternionf rotation = Eigen::Quaternionf::Identity(); // box → source frame, stored as w, x, y, z
    };

    struct box_object
    {
        std::uint32_t object_id = 0; // stable per sequence
        std::uint8_t class_id = 0; // the Avis class id (data/world/class_table.yaml)
        bool dynamic = false; // its poses are the instances with its id
        std::uint16_t semantic_id = 0; // the source's label
        std::uint32_t instance_id = 0; // the source's instance
        box_pose pose; // a dynamic object's first instance
        std::array<Eigen::Vector3d, 8> corners{}; // corner i takes +extent/2 on x for bit 0 of i, y bit 1, z bit 2
    };

    // The instances of one frame: instances[first_instance, first_instance + count)
    struct box_frame
    {
        std::int64_t timestamp_ns = 0;
        std::uint32_t first_instance = 0;
        std::uint32_t count = 0;
    };

    struct box_instance
    {
        std::uint32_t object_id = 0;
        box_pose pose;
    };

    struct box_file
    {
        std::vector<box_object> objects; // in object id order, each once
        std::vector<box_frame> frames; // timestamps strictly increasing
        std::vector<box_instance> instances; // grouped by frame, in object id order within a frame

        // nullptr when there's no object with the id
        const box_object* find_object(std::uint32_t object_id) const noexcept;

        // The instances of frames[frame]; frame < frames.size()
        std::span<const box_instance> instances_of(std::size_t frame) const noexcept;
    };

    // Reads a box file; source names it in messages. Fails with dataset_error_kind::pack_invalid for anything that
    // doesn't fit 04 §4.3: the signature, a version other than 1, a size that isn't the header's counts, object ids
    // out of order or repeated, a frame index whose timestamps don't increase or whose instance ranges aren't
    // consecutive and complete, instances out of object id order within a frame or of an object that isn't dynamic,
    // values that aren't finite or extents below zero.
    result<box_file> read_boxes(std::span<const std::byte> bytes, std::string_view source = "boxes.avb");

    // The same from a file, memory-mapped while it's read; io errors when it can't be mapped
    result<box_file> read_boxes(const std::filesystem::path& path);
} // namespace avis::dataset

#endif
