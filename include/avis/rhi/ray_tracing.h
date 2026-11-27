#ifndef AVIS_RHI_RAY_TRACING_H
#define AVIS_RHI_RAY_TRACING_H

// Acceleration structures for DXR 1.1 inline ray queries (docs/design/19-rhi-ray-tracing.md §3): their descriptions,
// handles and the ray_tracing view (docs/design/09-rhi.md §4.3). Builds are recorded on compute and graphics recorders
// (command_list.h). Free of D3D12 and <windows.h>.

#include "avis/enum_flags.h"
#include "avis/error.h"
#include "avis/rhi/types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace avis::rhi
{
    using acceleration_structure_handle = handle<struct acceleration_structure_tag>;

    enum class build_flags : std::uint8_t
    {
        prefer_fast_trace = 1,
        prefer_fast_build = 2,
        allow_update = 4,
        allow_compaction = 8
    };
} // namespace avis::rhi

ALLOW_FLAGS_FOR_ENUM(avis::rhi::build_flags)

namespace avis::rhi
{
    // D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT: results and scratch memory start at a multiple of this
    inline constexpr std::uint64_t acceleration_structure_alignment = 256;

    // The bytes of one packed instance (D3D12_RAYTRACING_INSTANCE_DESC), and the alignment of the instance array
    inline constexpr std::size_t instance_size = 64;
    inline constexpr std::size_t instance_alignment = 16;

    // The largest instance id: instance ids have 24 bits
    inline constexpr std::uint32_t maximum_instance_id = (1u << 24) - 1;

    // One bottom-level geometry: f32x3 positions with u32 indices, or a triangle list without indices when indices is
    // null (index_count 0)
    struct triangle_geometry
    {
        gpu_address vertices;
        std::uint32_t vertex_count = 0;
        std::uint32_t vertex_stride = 12; // bytes between positions
        gpu_address indices;
        std::uint32_t index_count = 0;
        gpu_address transform; // optional 3×4 row-major f32, 16-byte aligned, applied at build
        bool opaque = true;
    };

    struct bottom_level_description
    {
        std::span<const triangle_geometry> geometries;
        avis::flags<build_flags> flags{ avis::empty }; // flags' default constructor leaves the value uninitialised
    };

    // One top-level instance; write_instances packs it for the GPU
    struct instance_description
    {
        std::array<float, 12> transform{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 }; // 3×4 row-major, run frame (04a §2.4)
        std::uint32_t instance_id = 0; // up to maximum_instance_id: the caller's id (tile index, entity index)
        std::uint8_t mask = 0xFF; // visibility groups, own-vehicle masking (05 §5.4)
        acceleration_structure_handle bottom_level;
    };

    // instances is the GPU address of instance_count packed instances (write_instances), instance_alignment aligned
    struct top_level_description
    {
        gpu_address instances;
        std::uint32_t instance_count = 0;
        avis::flags<build_flags> flags{ avis::empty };
    };

    // The memory a build needs (GetRaytracingAccelerationStructurePrebuildInfo), each rounded up to a multiple of
    // acceleration_structure_alignment, so result is a valid create size. update_scratch is 0 without
    // build_flags::allow_update.
    struct build_sizes
    {
        std::uint64_t result = 0;
        std::uint64_t scratch = 0;
        std::uint64_t update_scratch = 0;

        bool operator==(const build_sizes&) const = default;
    };

    class render_hardware_interface;

    namespace d3d12
    {
        class acceleration_structure_manager;
    } // namespace d3d12

    // A view (§4.3): non-owning, copyable, built from the RHI and never outliving it. Needs ray tracing tier 1.1
    // (hardware_capabilities::raytracing): on a device without it, create fails with unsupported_hardware, and sizes
    // and write_instances assert in debug builds.
    class ray_tracing
    {
    public:
        explicit ray_tracing(render_hardware_interface& hardware_interface) noexcept;

        // Prebuild info; no GPU work, so the descriptions' addresses may still be null. Counts and formats are what
        // matter: a description that differs from the one built only in addresses gets the same sizes.
        build_sizes sizes(const bottom_level_description& description) const;
        build_sizes sizes(const top_level_description& description) const;

        // A committed buffer of result_size bytes on a default heap, in the acceleration-structure layout, with an SRV
        // in the bindless heap. Fails with invalid_argument for a size of 0 or one that isn't a multiple of
        // acceleration_structure_alignment.
        result<acceleration_structure_handle> create(std::uint64_t result_size, std::string_view name);

        // Deferred until the GPU is done with it (09 §23.8). A stale or invalid handle is a no-op and asserts in debug
        // builds.
        void destroy(acceleration_structure_handle handle) noexcept;

        // For RaytracingAccelerationStructure through ResourceDescriptorHeap (19 §4). A stale handle asserts and
        // returns the null descriptor, 0.
        bindless_index shader_resource(acceleration_structure_handle handle) const;

        // A stale handle asserts and returns the null address
        gpu_address address(acceleration_structure_handle handle) const;
        std::uint64_t size(acceleration_structure_handle handle) const;

        // The size a compaction needs, from the last write_compacted_size of the structure; valid once the list that
        // recorded it completed. 0 when none was recorded; the value of an earlier one while a later list runs.
        std::uint64_t compacted_size(acceleration_structure_handle handle) const;

        // Packs instances into destination, instance_size bytes each in the layout of D3D12_RAYTRACING_INSTANCE_DESC
        // (19 §3), resolving each bottom-level handle to its address; destination is caller-owned memory, usually an
        // upload buffer's mapped_bytes. Instance flags are 0 and the hit group contribution is 0. Fails with
        // invalid_argument for a destination that's too small or not instance_alignment aligned, or an instance id
        // above maximum_instance_id, and with invalid_handle for a stale bottom level, before anything is written.
        result<void>
            write_instances(std::span<const instance_description> instances, std::span<std::byte> destination) const;

    private:
        d3d12::acceleration_structure_manager* structures_;
    };
} // namespace avis::rhi

#endif
