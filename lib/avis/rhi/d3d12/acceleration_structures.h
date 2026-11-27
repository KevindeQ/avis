#ifndef AVIS_RHI_D3D12_ACCELERATION_STRUCTURES_H
#define AVIS_RHI_D3D12_ACCELERATION_STRUCTURES_H

// The owner of acceleration structures behind public handles, and the conversions of their descriptions
// (docs/design/19-rhi-ray-tracing.md §3). The ray_tracing view forwards to it; the recorders' builds use the
// conversions and the post-build buffers.

#include "avis/error.h"
#include "avis/rhi/d3d12/d3d12.h"
#include "avis/rhi/d3d12/leaf_mutex.h"
#include "avis/rhi/d3d12/resource_records.h"
#include "avis/rhi/d3d12/slot_map.h"
#include "avis/rhi/ray_tracing.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace avis::rhi::d3d12
{
    class descriptor_heaps;
    class device;
    class lifetime_manager;
    class memory_allocator;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS to_native(avis::flags<build_flags> flags) noexcept;

    // A bottom level's build inputs. inputs points into geometries, so the object isn't copyable or movable; build it
    // where it's used.
    struct bottom_level_inputs
    {
        explicit bottom_level_inputs(const bottom_level_description& description);

        bottom_level_inputs(const bottom_level_inputs&) = delete;
        bottom_level_inputs& operator=(const bottom_level_inputs&) = delete;

        std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    };

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS
    top_level_inputs(const top_level_description& description) noexcept;

    // Packs one instance into the 64 bytes of D3D12_RAYTRACING_INSTANCE_DESC
    D3D12_RAYTRACING_INSTANCE_DESC
    to_native(const instance_description& instance, gpu_address bottom_level) noexcept;

    // The free slots of the post-build buffers, one slot per live structure (§3, 17.3). Leaf-locked.
    class postbuild_slots
    {
    public:
        explicit postbuild_slots(std::uint32_t count);

        postbuild_slots(const postbuild_slots&) = delete;
        postbuild_slots& operator=(const postbuild_slots&) = delete;

        // The lowest free slot, or nothing when every slot is taken
        std::optional<postbuild_slot_lease> acquire();
        void release(std::uint32_t slot) noexcept;

        std::uint32_t free_count() const noexcept;

    private:
        mutable leaf_mutex mutex_{ "postbuild_slots::mutex_" };
        std::vector<std::uint32_t> free_; // descending, so the lowest slot is at the back
    };

    class acceleration_structure_manager
    {
    public:
        // One post-build slot of 8 bytes per live structure, in a GPU buffer and its readback copy (1 MiB in all)
        static constexpr std::uint32_t maximum_structures = 65'536;

        // Without tier 1.1 nothing is allocated, and create fails
        static result<std::unique_ptr<acceleration_structure_manager>> create(
            device& device, descriptor_heaps& descriptors, lifetime_manager& lifetime, memory_allocator& allocator);

        acceleration_structure_manager(const acceleration_structure_manager&) = delete;
        acceleration_structure_manager& operator=(const acceleration_structure_manager&) = delete;

        // hardware_capabilities::raytracing is tier 1.1
        bool supported() const noexcept;

        build_sizes sizes(const bottom_level_description& description) const;
        build_sizes sizes(const top_level_description& description) const;
        build_sizes sizes(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs) const;

        // The native buffer, its SRV and a post-build slot, then the slot map insert. out_of_memory when
        // maximum_structures are alive.
        result<acceleration_structure_handle> create(std::uint64_t size, std::string_view name);

        // Extracts the record and hands it to lifetime_manager::destroy. A stale or invalid handle is a no-op and
        // asserts in debug builds.
        void destroy(acceleration_structure_handle handle) noexcept;

        // Lock-free (§21.2); nullptr for a stale handle
        const acceleration_structure_record* find(acceleration_structure_handle handle) const noexcept;

        result<void>
            write_instances(std::span<const instance_description> instances, std::span<std::byte> destination) const;

        // The post-build buffers (17.3): write_compacted_size emits into the record's slot of postbuild_buffer (UAV)
        // and copies it to the same offset of readback_buffer
        ID3D12Resource& postbuild_buffer() const noexcept;
        ID3D12Resource& readback_buffer() const noexcept;
        static std::uint64_t postbuild_offset(const acceleration_structure_record& record) noexcept;
        gpu_address postbuild_address(const acceleration_structure_record& record) const noexcept;

        // The compacted size in the record's readback slot, 0 when no write_compacted_size was recorded. Valid once
        // the list that wrote it completed.
        std::uint64_t compacted_size(const acceleration_structure_record& record) const noexcept;

        // Slots ever used (slot_map::slots_used), and free post-build slots, for tests
        std::uint32_t slots_used() const noexcept;
        std::uint32_t free_postbuild_slots() const noexcept;

    private:
        acceleration_structure_manager(
            device& device,
            descriptor_heaps& descriptors,
            lifetime_manager& lifetime,
            memory_allocator& allocator) noexcept;

        device& device_;
        descriptor_heaps& descriptors_;
        lifetime_manager& lifetime_;
        memory_allocator& allocator_;
        buffer_record postbuild_; // gpu_only, unordered access
        buffer_record readback_; // readback, mapped
        // Declared before the slot map: records still alive at shutdown return their slots while it's destroyed
        std::unique_ptr<postbuild_slots> slots_;
        slot_map<acceleration_structure_record> structures_;
    };
} // namespace avis::rhi::d3d12

#endif
