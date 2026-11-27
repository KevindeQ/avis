#ifndef AVIS_RHI_D3D12_ACCELERATION_STRUCTURES_H
#define AVIS_RHI_D3D12_ACCELERATION_STRUCTURES_H

// The owner of acceleration structures behind public handles, and the conversions of their descriptions
// (docs/design/19-rhi-ray-tracing.md §3). The ray_tracing view forwards to it; builds (17.3) use the conversions.

#include "avis/error.h"
#include "avis/rhi/d3d12/d3d12.h"
#include "avis/rhi/d3d12/resource_records.h"
#include "avis/rhi/d3d12/slot_map.h"
#include "avis/rhi/ray_tracing.h"

#include <cstddef>
#include <cstdint>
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

    class acceleration_structure_manager
    {
    public:
        acceleration_structure_manager(
            device& device,
            descriptor_heaps& descriptors,
            lifetime_manager& lifetime,
            memory_allocator& allocator) noexcept;

        acceleration_structure_manager(const acceleration_structure_manager&) = delete;
        acceleration_structure_manager& operator=(const acceleration_structure_manager&) = delete;

        // hardware_capabilities::raytracing is tier 1.1
        bool supported() const noexcept;

        build_sizes sizes(const bottom_level_description& description) const;
        build_sizes sizes(const top_level_description& description) const;

        // The native buffer, then its SRV, then the slot map insert
        result<acceleration_structure_handle> create(std::uint64_t size, std::string_view name);

        // Extracts the record and hands it to lifetime_manager::destroy. A stale or invalid handle is a no-op and
        // asserts in debug builds.
        void destroy(acceleration_structure_handle handle) noexcept;

        // Lock-free (§21.2); nullptr for a stale handle
        const acceleration_structure_record* find(acceleration_structure_handle handle) const noexcept;

        result<void>
            write_instances(std::span<const instance_description> instances, std::span<std::byte> destination) const;

        // Slots ever used (slot_map::slots_used), for tests
        std::uint32_t slots_used() const noexcept;

    private:
        build_sizes sizes(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs) const;

        device& device_;
        descriptor_heaps& descriptors_;
        lifetime_manager& lifetime_;
        memory_allocator& allocator_;
        slot_map<acceleration_structure_record> structures_;
    };
} // namespace avis::rhi::d3d12

#endif
