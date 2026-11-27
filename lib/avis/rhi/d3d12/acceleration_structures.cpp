#include "avis/rhi/d3d12/acceleration_structures.h"

#include "avis/rhi/d3d12/check.h"
#include "avis/rhi/d3d12/deferred_release.h"
#include "avis/rhi/d3d12/descriptor_heaps.h"
#include "avis/rhi/d3d12/device.h"
#include "avis/rhi/d3d12/lifetime_manager.h"
#include "avis/rhi/d3d12/memory_allocator.h"
#include "avis/rhi/error.h"

#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace avis::rhi::d3d12
{
    static_assert(sizeof(D3D12_RAYTRACING_INSTANCE_DESC) == instance_size);
    static_assert(D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT == instance_alignment);
    static_assert(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT == acceleration_structure_alignment);

    namespace
    {
        avis::error invalid(std::string message)
        {
            return make_error(error_kind::invalid_argument, std::move(message));
        }

        std::string label(const std::string_view name)
        {
            return name.empty() ? std::string{ "acceleration structure" } :
                                  std::format("acceleration structure '{}'", name);
        }
    } // namespace

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS to_native(const avis::flags<build_flags> flags) noexcept
    {
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS native =
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
        if (flags.count(build_flags::prefer_fast_trace) != 0)
        {
            native |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        }
        if (flags.count(build_flags::prefer_fast_build) != 0)
        {
            native |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        }
        if (flags.count(build_flags::allow_update) != 0)
        {
            native |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        }
        if (flags.count(build_flags::allow_compaction) != 0)
        {
            native |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
        }
        return native;
    }

    bottom_level_inputs::bottom_level_inputs(const bottom_level_description& description)
    {
        geometries.reserve(description.geometries.size());
        for (const triangle_geometry& geometry : description.geometries)
        {
            const bool indexed = geometry.index_count != 0;
            geometries.push_back(D3D12_RAYTRACING_GEOMETRY_DESC{
                .Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES,
                .Flags = geometry.opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE,
                .Triangles = {
                    .Transform3x4 = geometry.transform.value,
                    .IndexFormat = indexed ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_UNKNOWN,
                    .VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT,
                    .IndexCount = geometry.index_count,
                    .VertexCount = geometry.vertex_count,
                    .IndexBuffer = indexed ? geometry.indices.value : 0,
                    .VertexBuffer = { .StartAddress = geometry.vertices.value, .StrideInBytes = geometry.vertex_stride },
                },
            });
        }
        inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{
            .Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
            .Flags = to_native(description.flags),
            .NumDescs = static_cast<UINT>(geometries.size()),
            .DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY,
            .pGeometryDescs = geometries.data(),
        };
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS
    top_level_inputs(const top_level_description& description) noexcept
    {
        return D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{
            .Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL,
            .Flags = to_native(description.flags),
            .NumDescs = description.instance_count,
            .DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY,
            .InstanceDescs = description.instances.value,
        };
    }

    D3D12_RAYTRACING_INSTANCE_DESC
    to_native(const instance_description& instance, const gpu_address bottom_level) noexcept
    {
        D3D12_RAYTRACING_INSTANCE_DESC native{};
        for (std::size_t row = 0; row < 3; ++row)
        {
            for (std::size_t column = 0; column < 4; ++column)
            {
                native.Transform[row][column] = instance.transform[row * 4 + column];
            }
        }
        native.InstanceID = instance.instance_id & maximum_instance_id;
        native.InstanceMask = instance.mask;
        native.InstanceContributionToHitGroupIndex = 0;
        native.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        native.AccelerationStructure = bottom_level.value;
        return native;
    }

    acceleration_structure_manager::acceleration_structure_manager(
        device& device, descriptor_heaps& descriptors, lifetime_manager& lifetime, memory_allocator& allocator) noexcept
        :
        device_{ device },
        descriptors_{ descriptors },
        lifetime_{ lifetime },
        allocator_{ allocator }
    {}

    bool acceleration_structure_manager::supported() const noexcept
    {
        return device_.capabilities().raytracing == raytracing_tier::tier_1_1;
    }

    build_sizes
        acceleration_structure_manager::sizes(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs) const
    {
        if (!supported())
        {
            AVIS_RHI_CHECK(false, "ray_tracing::sizes: the device has no ray tracing tier 1.1");
            return {};
        }
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
        device_.native().GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
        // Drivers needn't report multiples of the alignment; rounded up, a result size is a valid create size, and
        // results and scratch areas can be carved from one buffer back to back
        const auto round_up = [](const std::uint64_t size)
        {
            return (size + acceleration_structure_alignment - 1) / acceleration_structure_alignment *
                   acceleration_structure_alignment;
        };
        return build_sizes{
            .result = round_up(info.ResultDataMaxSizeInBytes),
            .scratch = round_up(info.ScratchDataSizeInBytes),
            .update_scratch = round_up(info.UpdateScratchDataSizeInBytes),
        };
    }

    build_sizes acceleration_structure_manager::sizes(const bottom_level_description& description) const
    {
        const bottom_level_inputs inputs{ description };
        return sizes(inputs.inputs);
    }

    build_sizes acceleration_structure_manager::sizes(const top_level_description& description) const
    {
        return sizes(top_level_inputs(description));
    }

    result<acceleration_structure_handle>
        acceleration_structure_manager::create(const std::uint64_t size, const std::string_view name)
    {
        if (!supported())
        {
            return std::unexpected(make_error(
                error_kind::unsupported_hardware,
                std::format(
                    "{}: acceleration structures need ray tracing tier 1.1, the adapter reports {}",
                    label(name),
                    to_string(device_.capabilities().raytracing))));
        }
        if (size == 0)
        {
            return std::unexpected(invalid(std::format("{}: size is 0", label(name))));
        }
        if (size % acceleration_structure_alignment != 0)
        {
            return std::unexpected(invalid(
                std::format(
                    "{}: size {} isn't a multiple of {}", label(name), size, acceleration_structure_alignment)));
        }

        auto record = allocator_.create_acceleration_structure(size, name);
        if (!record)
        {
            return std::unexpected(std::move(record.error()));
        }
        AVIS_RHI_CHECK(
            record->address.value % acceleration_structure_alignment == 0,
            std::format("{}: the committed buffer isn't 256-byte aligned", label(name)));

        auto srv = descriptors_.create_acceleration_structure_srv(record->address);
        if (!srv)
        {
            return std::unexpected(std::move(srv.error()));
        }
        record->srv = std::move(*srv);

        auto bits = structures_.insert(std::move(*record));
        if (!bits)
        {
            return std::unexpected(std::move(bits.error()));
        }
        return to_handle<acceleration_structure_handle>(*bits);
    }

    void acceleration_structure_manager::destroy(const acceleration_structure_handle handle) noexcept
    {
        std::optional<acceleration_structure_record> record = structures_.extract(to_bits(handle));
        if (!record)
        {
            AVIS_RHI_CHECK(false, "destroy: stale or invalid acceleration structure handle");
            return;
        }
        lifetime_.destroy(release_entry{ std::move(*record) }); // out of memory terminates (§23.8)
    }

    const acceleration_structure_record*
        acceleration_structure_manager::find(const acceleration_structure_handle handle) const noexcept
    {
        return structures_.find(to_bits(handle));
    }

    result<void> acceleration_structure_manager::write_instances(
        const std::span<const instance_description> instances, const std::span<std::byte> destination) const
    {
        AVIS_RHI_CHECK(supported(), "ray_tracing::write_instances: the device has no ray tracing tier 1.1");
        if (destination.size() < instances.size() * instance_size)
        {
            return std::unexpected(invalid(
                std::format(
                    "write_instances: {} instances need {} bytes, the destination has {}",
                    instances.size(),
                    instances.size() * instance_size,
                    destination.size())));
        }
        if (reinterpret_cast<std::uintptr_t>(destination.data()) % instance_alignment != 0)
        {
            return std::unexpected(
                invalid(std::format("write_instances: the destination isn't {}-byte aligned", instance_alignment)));
        }

        // Everything is checked before the first byte is written
        std::vector<gpu_address> bottom_levels;
        bottom_levels.reserve(instances.size());
        for (std::size_t index = 0; index < instances.size(); ++index)
        {
            const instance_description& instance = instances[index];
            if (instance.instance_id > maximum_instance_id)
            {
                return std::unexpected(invalid(
                    std::format(
                        "write_instances: instance {} has id {}, above the 24-bit maximum {}",
                        index,
                        instance.instance_id,
                        maximum_instance_id)));
            }
            const acceleration_structure_record* const record = find(instance.bottom_level);
            if (record == nullptr)
            {
                return std::unexpected(make_error(
                    error_kind::invalid_handle,
                    std::format("write_instances: instance {} has a stale or invalid bottom-level handle", index)));
            }
            bottom_levels.push_back(record->address);
        }

        for (std::size_t index = 0; index < instances.size(); ++index)
        {
            const D3D12_RAYTRACING_INSTANCE_DESC native = to_native(instances[index], bottom_levels[index]);
            std::memcpy(destination.data() + index * instance_size, &native, instance_size);
        }
        return {};
    }

    std::uint32_t acceleration_structure_manager::slots_used() const noexcept
    {
        return structures_.slots_used();
    }
} // namespace avis::rhi::d3d12
