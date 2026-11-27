#include "avis/rhi/ray_tracing.h"

#include "avis/rhi/d3d12/acceleration_structures.h"
#include "avis/rhi/d3d12/check.h"
#include "avis/rhi/d3d12/device_state.h"
#include "avis/rhi/render_hardware_interface.h"

namespace avis::rhi
{
    ray_tracing::ray_tracing(render_hardware_interface& hardware_interface) noexcept :
        structures_{ &hardware_interface.state().acceleration_structures() }
    {}

    build_sizes ray_tracing::sizes(const bottom_level_description& description) const
    {
        return structures_->sizes(description);
    }

    build_sizes ray_tracing::sizes(const top_level_description& description) const
    {
        return structures_->sizes(description);
    }

    result<acceleration_structure_handle>
        ray_tracing::create(const std::uint64_t result_size, const std::string_view name)
    {
        return structures_->create(result_size, name);
    }

    void ray_tracing::destroy(const acceleration_structure_handle handle) noexcept
    {
        structures_->destroy(handle);
    }

    bindless_index ray_tracing::shader_resource(const acceleration_structure_handle handle) const
    {
        const d3d12::acceleration_structure_record* const record = structures_->find(handle);
        if (record == nullptr)
        {
            AVIS_RHI_CHECK(false, "ray_tracing::shader_resource: stale or invalid acceleration structure handle");
            return {};
        }
        return record->srv.index();
    }

    gpu_address ray_tracing::address(const acceleration_structure_handle handle) const
    {
        const d3d12::acceleration_structure_record* const record = structures_->find(handle);
        if (record == nullptr)
        {
            AVIS_RHI_CHECK(false, "ray_tracing::address: stale or invalid acceleration structure handle");
            return {};
        }
        return record->address;
    }

    std::uint64_t ray_tracing::size(const acceleration_structure_handle handle) const
    {
        const d3d12::acceleration_structure_record* const record = structures_->find(handle);
        if (record == nullptr)
        {
            AVIS_RHI_CHECK(false, "ray_tracing::size: stale or invalid acceleration structure handle");
            return 0;
        }
        return record->size;
    }

    std::uint64_t ray_tracing::compacted_size(const acceleration_structure_handle handle) const
    {
        const d3d12::acceleration_structure_record* const record = structures_->find(handle);
        if (record == nullptr)
        {
            AVIS_RHI_CHECK(false, "ray_tracing::compacted_size: stale or invalid acceleration structure handle");
            return 0;
        }
        return record->compacted_size->load(std::memory_order_acquire);
    }

    result<void> ray_tracing::write_instances(
        const std::span<const instance_description> instances, const std::span<std::byte> destination) const
    {
        return structures_->write_instances(instances, destination);
    }
} // namespace avis::rhi
