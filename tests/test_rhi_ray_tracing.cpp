// Ray tracing in the RHI (docs/tasks/17-rhi-ray-tracing.md): the capability, require_raytracing and the adapter
// preference (17.1); the ray_tracing view, acceleration-structure handles and write_instances (17.2); builds,
// compaction and barriers (17.3); inline ray queries in a compute shader (17.4).
// The capability tests run on every adapter, WARP included; [raytracing] tests need tier 1.1.
// The WARP of Windows 11 build 26300 reports tier 1.1 too, so a refusal is tested when an adapter lacks it and through
// the gate's row otherwise.

#include "helpers/log_capture.h"
#include "helpers/recorded_assertions.h"
#include "helpers/rhi_fixture.h"
#include "helpers/rhi_waits.h"
#include "rhi_test_ray_query_shader.h"

#include "avis/rhi/command_list.h"
#include "avis/rhi/completion_driver.h"
#include "avis/rhi/configuration.h"
#include "avis/rhi/d3d12/acceleration_structures.h"
#include "avis/rhi/d3d12/adapter_selector.h"
#include "avis/rhi/d3d12/capability_gate.h"
#include "avis/rhi/d3d12/com_ptr.h"
#include "avis/rhi/d3d12/device_state.h"
#include "avis/rhi/d3d12/lifetime_manager.h"
#include "avis/rhi/error.h"
#include "avis/rhi/pipeline.h"
#include "avis/rhi/queue.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/rhi/resources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace avis::rhi;

    avis::rhi::com_ptr<d3d12::factory_interface> make_factory()
    {
        avis::rhi::com_ptr<d3d12::factory_interface> factory;
        REQUIRE(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
        return factory;
    }

    // One adapter as the gate sees it on its own: its candidate and, when it passes, its capabilities
    struct adapter_report
    {
        d3d12::adapter_candidate candidate;
        std::optional<hardware_capabilities> capabilities;
    };

    // Every candidate in selection order (WARP last), each run through the gate alone by its LUID
    std::vector<adapter_report> report_adapters(d3d12::factory_interface& factory)
    {
        const d3d12::adapter_selector all{ factory, { .allow_software_adapter = true } };
        auto candidates = all.enumerate();
        REQUIRE(candidates.has_value());

        std::vector<adapter_report> reports;
        for (auto& candidate : *candidates)
        {
            d3d12::adapter_selector one{ factory, { .adapter = candidate.luid } };
            auto selected = one.select();
            reports.push_back(
                { std::move(candidate), selected ? std::optional{ std::move(selected->capabilities) } : std::nullopt });
        }
        return reports;
    }

    bool has_tier_1_1(const adapter_report& report)
    {
        return report.capabilities.has_value() && report.capabilities->raytracing == raytracing_tier::tier_1_1;
    }
} // namespace

TEST_CASE("raytracing_tier names", "[rhi][unit]")
{
    CHECK(to_string(raytracing_tier::none) == "none");
    CHECK(to_string(raytracing_tier::tier_1_0) == "tier 1.0");
    CHECK(to_string(raytracing_tier::tier_1_1) == "tier 1.1");
    CHECK(hardware_capabilities{}.raytracing == raytracing_tier::none);
    CHECK_FALSE(render_hardware_interface_configuration{}.require_raytracing);
    CHECK(adapter_configuration{}.preference == adapter_preference::high_performance);
}

TEST_CASE("the gate's ray-tracing row", "[rhi][unit]")
{
    // Every adapter of the development machine has tier 1.1, WARP included, so the refusal is checked here
    for (const raytracing_tier tier : { raytracing_tier::none, raytracing_tier::tier_1_0, raytracing_tier::tier_1_1 })
    {
        CHECK(d3d12::check_raytracing_tier(tier, false).has_value());
    }
    CHECK(d3d12::check_raytracing_tier(raytracing_tier::tier_1_1, true).has_value());

    for (const raytracing_tier tier : { raytracing_tier::none, raytracing_tier::tier_1_0 })
    {
        const auto refused = d3d12::check_raytracing_tier(tier, true);
        REQUIRE_FALSE(refused.has_value());
        CHECK(is_error(refused.error(), error_kind::unsupported_hardware));
        CHECK(
            refused.error().message ==
            std::format("capability gate: raytracing tier requires tier 1.1, the adapter reports {}", to_string(tier)));
    }
}

TEST_CASE("the ray-tracing tier is reported for every adapter", "[rhi]")
{
    const auto factory = make_factory();
    const auto reports = report_adapters(*factory.get());
    REQUIRE_FALSE(reports.empty());

    std::string tiers;
    for (const auto& report : reports)
    {
        INFO(report.candidate.name);
        REQUIRE(report.capabilities.has_value()); // every adapter of a development machine passes the gate
        tiers += std::format(
            "\n  '{}'{}: ray tracing {}",
            report.candidate.name,
            report.candidate.software ? " (software)" : "",
            to_string(report.capabilities->raytracing));
    }
    WARN("adapters:" << tiers);

    // What the RHI reports after create is what the gate read
    avis::tests::test_rhi hardware_interface;
    const auto& created = hardware_interface->capabilities();
    const auto same =
        std::ranges::find_if(reports, [&](const auto& report) { return report.candidate.luid == created.luid; });
    REQUIRE(same != reports.end());
    CHECK(created.raytracing == same->capabilities->raytracing);
}

TEST_CASE("require_raytracing refuses adapters without tier 1.1", "[rhi]")
{
    const auto factory = make_factory();
    const auto reports = report_adapters(*factory.get());

    SECTION("an adapter without it fails with unsupported_hardware naming the tier")
    {
        const auto without = std::ranges::find_if(reports, [](const auto& report) { return !has_tier_1_1(report); });
        if (without == reports.end())
        {
            SKIP("every adapter has ray tracing tier 1.1");
        }
        INFO(without->candidate.name);

        d3d12::adapter_selector selector{ *factory.get(), { .adapter = without->candidate.luid }, true };
        const auto selected = selector.select();
        REQUIRE_FALSE(selected.has_value());
        CHECK(is_error(selected.error(), error_kind::unsupported_hardware));
        CHECK(selected.error().message.contains(without->candidate.name));
        CHECK(selected.error().message.contains(
            std::format(
                "raytracing tier requires tier 1.1, the adapter reports {}",
                to_string(without->capabilities->raytracing))));

        // Through create too, and without require_raytracing the same adapter creates as before
        render_hardware_interface_configuration configuration = avis::tests::test_rhi_configuration();
        configuration.adapter.adapter = without->candidate.luid;
        configuration.require_raytracing = true;
        const auto refused = render_hardware_interface::create(configuration);
        REQUIRE_FALSE(refused.has_value());
        CHECK(is_error(refused.error(), error_kind::unsupported_hardware));
        CHECK(refused.error().message.contains("raytracing tier requires tier 1.1"));

        configuration.require_raytracing = false;
        avis::tests::test_rhi created{ configuration };
        CHECK(created->capabilities().luid == without->candidate.luid);
        CHECK(created->capabilities().raytracing == without->capabilities->raytracing);
    }

    SECTION("without a LUID, selection skips to an adapter that has it")
    {
        d3d12::adapter_selector selector{ *factory.get(), { .allow_software_adapter = true }, true };
        const auto selected = selector.select();

        const auto first = std::ranges::find_if(reports, has_tier_1_1);
        if (first == reports.end())
        {
            REQUIRE_FALSE(selected.has_value());
            CHECK(is_error(selected.error(), error_kind::unsupported_hardware));
            CHECK(selector.rejections().size() == reports.size());
            return;
        }
        REQUIRE(selected.has_value());
        CHECK(selected->capabilities.luid == first->candidate.luid);
        CHECK(selected->capabilities.raytracing == raytracing_tier::tier_1_1);
        // Every adapter tried before it was rejected for the tier
        CHECK(selector.rejections().size() == static_cast<std::size_t>(first - reports.begin()));
        for (const auto& rejection : selector.rejections())
        {
            CHECK(rejection.reason.message.contains("raytracing tier"));
        }
    }
}

TEST_CASE("prefer_raytracing picks an adapter with tier 1.1 when there is one", "[rhi]")
{
    const auto factory = make_factory();
    const auto reports = report_adapters(*factory.get());
    const auto first_passing =
        std::ranges::find_if(reports, [](const auto& report) { return report.capabilities.has_value(); });
    REQUIRE(first_passing != reports.end());
    const auto first_with_tier = std::ranges::find_if(reports, has_tier_1_1);
    const auto& expected = first_with_tier != reports.end() ? *first_with_tier : *first_passing;

    SECTION("in the selector")
    {
        d3d12::adapter_selector selector{
            *factory.get(), { .allow_software_adapter = true, .preference = adapter_preference::prefer_raytracing }
        };
        const auto selected = selector.select();
        REQUIRE(selected.has_value());
        CHECK(selected->capabilities.luid == expected.candidate.luid);
        CHECK(selector.rejections().empty()); // passing without the tier isn't a rejection
    }

    SECTION("without the preference, the first adapter that passes")
    {
        d3d12::adapter_selector selector{ *factory.get(), { .allow_software_adapter = true } };
        const auto selected = selector.select();
        REQUIRE(selected.has_value());
        CHECK(selected->capabilities.luid == first_passing->candidate.luid);
    }

    SECTION("a configured LUID wins over the preference")
    {
        const auto& last = reports.back(); // WARP
        REQUIRE(last.capabilities.has_value());
        d3d12::adapter_selector selector{
            *factory.get(), { .adapter = last.candidate.luid, .preference = adapter_preference::prefer_raytracing }
        };
        const auto selected = selector.select();
        REQUIRE(selected.has_value());
        CHECK(selected->capabilities.luid == last.candidate.luid);
    }

    SECTION("through create, with the choice in the log")
    {
        render_hardware_interface_configuration configuration;
        configuration.adapter.preference = adapter_preference::prefer_raytracing;
        if (avis::tests::test_rhi_configuration().adapter.adapter.has_value())
        {
            SKIP("AVIS_TEST_ADAPTER=warp sets the LUID");
        }
        avis::tests::test_rhi hardware_interface{ configuration };
        CHECK(hardware_interface->capabilities().luid == expected.candidate.luid);
        CHECK(hardware_interface.log().contains(
            std::format("ray tracing {})", to_string(hardware_interface->capabilities().raytracing))));
    }
}

TEST_CASE("the development GPU has ray tracing tier 1.1", "[rhi][raytracing]")
{
    const auto factory = make_factory();
    const auto reports = report_adapters(*factory.get());
    const auto hardware = std::ranges::find_if(reports, has_tier_1_1);
    if (hardware == reports.end())
    {
        SKIP("no adapter with ray tracing tier 1.1 (WARP has none)");
    }
    CHECK_FALSE(hardware->candidate.software);

    render_hardware_interface_configuration configuration;
    configuration.adapter.adapter = hardware->candidate.luid;
    configuration.require_raytracing = true;
    avis::tests::test_rhi hardware_interface{ configuration };
    CHECK(hardware_interface->capabilities().raytracing == raytracing_tier::tier_1_1);
}

// --- 17.2: the ray_tracing view ---

namespace
{
    // Skips the test on a device without tier 1.1
    void require_tier_1_1(avis::tests::test_rhi& hardware_interface)
    {
        if (hardware_interface->capabilities().raytracing != raytracing_tier::tier_1_1)
        {
            SKIP("the adapter has no ray tracing tier 1.1");
        }
    }

    // Two triangles of a unit quad: four f32x3 positions and six u32 indices in one upload buffer
    struct quad_geometry
    {
        buffer_handle buffer;
        triangle_geometry geometry;
    };

    quad_geometry make_quad(resources& resources)
    {
        constexpr std::array<float, 12> positions{ 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
        constexpr std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
        const auto buffer = resources.create_buffer(
            { .size = 256,
              .usage = buffer_usage::shader_resource,
              .memory = memory_type::upload,
              .debug_name = "quad" });
        REQUIRE(buffer.has_value());
        const std::span<std::byte> bytes = resources.mapped_bytes(*buffer);
        std::memcpy(bytes.data(), positions.data(), sizeof(positions));
        std::memcpy(bytes.data() + 128, indices.data(), sizeof(indices));

        const gpu_address base = resources.buffer_address(*buffer);
        return { *buffer,
                 triangle_geometry{ .vertices = base,
                                    .vertex_count = 4,
                                    .vertex_stride = 12,
                                    .indices = { base.value + 128 },
                                    .index_count = 6 } };
    }

    bool aligned(const std::uint64_t value)
    {
        return value % acceleration_structure_alignment == 0;
    }

    template<class T>
    T load(const std::byte* bytes)
    {
        T value{};
        std::memcpy(&value, bytes, sizeof(T));
        return value;
    }
} // namespace

TEST_CASE("build descriptions convert to D3D12's inputs", "[rhi][unit]")
{
    CHECK(
        d3d12::to_native(avis::flags<build_flags>{ avis::empty }) ==
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE);
    CHECK(
        d3d12::to_native(build_flags::prefer_fast_trace | build_flags::allow_compaction) ==
        (D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
         D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION));
    CHECK(
        d3d12::to_native(build_flags::prefer_fast_build | build_flags::allow_update) ==
        (D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD |
         D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE));

    const std::array<triangle_geometry, 2> geometries{
        triangle_geometry{ .vertices = { 0x10000 }, .vertex_count = 3, .vertex_stride = 16 },
        triangle_geometry{ .vertices = { 0x20000 },
                           .vertex_count = 4,
                           .indices = { 0x30000 },
                           .index_count = 6,
                           .transform = { 0x40000 },
                           .opaque = false },
    };
    const d3d12::bottom_level_inputs inputs{ { .geometries = geometries, .flags = build_flags::allow_update } };
    REQUIRE(inputs.inputs.NumDescs == 2);
    CHECK(inputs.inputs.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL);
    CHECK(inputs.inputs.Flags == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE);
    CHECK(inputs.inputs.pGeometryDescs == inputs.geometries.data());

    const D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC& unindexed = inputs.geometries[0].Triangles;
    CHECK(inputs.geometries[0].Flags == D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE);
    CHECK(unindexed.IndexFormat == DXGI_FORMAT_UNKNOWN);
    CHECK(unindexed.IndexBuffer == 0);
    CHECK(unindexed.VertexFormat == DXGI_FORMAT_R32G32B32_FLOAT);
    CHECK(unindexed.VertexBuffer.StartAddress == 0x10000);
    CHECK(unindexed.VertexBuffer.StrideInBytes == 16);
    CHECK(unindexed.Transform3x4 == 0);

    const D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC& indexed = inputs.geometries[1].Triangles;
    CHECK(inputs.geometries[1].Flags == D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
    CHECK(indexed.IndexFormat == DXGI_FORMAT_R32_UINT);
    CHECK(indexed.IndexCount == 6);
    CHECK(indexed.IndexBuffer == 0x30000);
    CHECK(indexed.VertexCount == 4);
    CHECK(indexed.Transform3x4 == 0x40000);

    const auto top = d3d12::top_level_inputs({ .instances = { 0x50000 }, .instance_count = 7 });
    CHECK(top.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL);
    CHECK(top.NumDescs == 7);
    CHECK(top.InstanceDescs == 0x50000);
    CHECK(top.DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY);
}

TEST_CASE("ray_tracing::sizes are non-zero and aligned", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface;
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    const ray_tracing tracing{ *hardware_interface };
    const quad_geometry quad = make_quad(resources);

    const bottom_level_description bottom{ .geometries = std::span{ &quad.geometry, 1 },
                                           .flags = build_flags::prefer_fast_trace };
    const build_sizes sizes = tracing.sizes(bottom);
    CHECK(sizes.result > 0);
    CHECK(sizes.scratch > 0);
    CHECK(aligned(sizes.result));
    CHECK(aligned(sizes.scratch));
    CHECK(sizes.update_scratch == 0);

    // Counts and formats decide the sizes, not addresses
    triangle_geometry without_addresses = quad.geometry;
    without_addresses.vertices = {};
    without_addresses.indices = {};
    CHECK(
        tracing.sizes({ .geometries = std::span{ &without_addresses, 1 }, .flags = build_flags::prefer_fast_trace }) ==
        sizes);

    const build_sizes updatable =
        tracing.sizes({ .geometries = std::span{ &quad.geometry, 1 }, .flags = build_flags::allow_update });
    // The AMD driver asks for update scratch, WARP for none: 0 is allowed
    CHECK(aligned(updatable.update_scratch));
    CHECK(updatable.result > 0);

    const build_sizes top = tracing.sizes(top_level_description{ .instance_count = 2 });
    CHECK(top.result > 0);
    CHECK(top.scratch > 0);
    CHECK(aligned(top.result));
    CHECK(aligned(top.scratch));
    CHECK(tracing.sizes(top_level_description{ .instance_count = 2000 }).result > top.result);

    resources.destroy(quad.buffer);
}

TEST_CASE("ray_tracing::create gives an aligned structure with an SRV", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface;
    require_tier_1_1(hardware_interface);
    ray_tracing tracing{ *hardware_interface };

    const auto first = tracing.create(4096, "first");
    const auto second = tracing.create(65536 + 256, "second");
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(*first != *second);

    const std::array<std::pair<acceleration_structure_handle, std::uint64_t>, 2> created{
        std::pair{ *first, std::uint64_t{ 4096 } }, std::pair{ *second, std::uint64_t{ 65536 + 256 } }
    };
    for (const auto& [handle, size] : created)
    {
        CHECK(tracing.size(handle) == size);
        CHECK(tracing.address(handle).value != 0);
        CHECK(aligned(tracing.address(handle).value));
        CHECK(tracing.shader_resource(handle).value != 0);
        CHECK(tracing.compacted_size(handle) == 0);
    }
    CHECK(tracing.shader_resource(*first) != tracing.shader_resource(*second));
    CHECK(tracing.address(*first) != tracing.address(*second));

    // The record holds a native acceleration-structure buffer with the name
    const d3d12::acceleration_structure_record* const record =
        hardware_interface->state().acceleration_structures().find(*first);
    REQUIRE(record != nullptr);
    CHECK(record->name == "first");
    const D3D12_RESOURCE_DESC native = record->resource->GetDesc();
    CHECK(native.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER);
    CHECK((native.Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE) != 0);
    CHECK((native.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0);

    SECTION("invalid sizes")
    {
        const auto empty = tracing.create(0, "empty");
        REQUIRE_FALSE(empty.has_value());
        CHECK(is_error(empty.error(), error_kind::invalid_argument));
        CHECK(empty.error().message.contains("acceleration structure 'empty': size is 0"));

        const auto unaligned = tracing.create(1000, "unaligned");
        REQUIRE_FALSE(unaligned.has_value());
        CHECK(is_error(unaligned.error(), error_kind::invalid_argument));
        CHECK(unaligned.error().message.contains("isn't a multiple of 256"));
    }

    tracing.destroy(*first);
    tracing.destroy(*second);
}

TEST_CASE("a destroyed acceleration structure is released after the GPU is done", "[rhi][raytracing]")
{
    avis::tests::recorded_assertions assertions;
    avis::tests::test_rhi hardware_interface;
    require_tier_1_1(hardware_interface);
    hardware_interface.accept_errors(); // the stale-handle calls assert
    avis::tests::rhi_gate gate{ hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    d3d12::lifetime_manager& lifetime = hardware_interface->state().lifetime();
    completion_driver driver{ *hardware_interface };

    const auto structure = tracing.create(4096, "released");
    REQUIRE(structure.has_value());
    const bindless_index index = tracing.shader_resource(*structure);

    // In flight on the compute queue when it's destroyed
    const synchronization_point point = gate.point(queue_type::compute, 1);
    tracing.destroy(*structure);
    CHECK(hardware_interface->state().acceleration_structures().find(*structure) == nullptr);
    CHECK(lifetime.releases().tagged() == 1);

    driver.poll_completions();
    CHECK(lifetime.releases().tagged() == 1); // the GPU isn't done
    const auto while_pending = tracing.create(4096, "while pending");
    REQUIRE(while_pending.has_value());
    CHECK(tracing.shader_resource(*while_pending) != index); // the SRV isn't back on the free list

    gate.open(1);
    hardware_interface.wait_for(point);
    CHECK(lifetime.releases().tagged() == 0);
    const auto after = tracing.create(4096, "after");
    REQUIRE(after.has_value());
    CHECK(tracing.shader_resource(*after) == index); // freed: its SRV index is reused

    // A stale handle is caught by the generation check, though its slot may hold a new structure
    assertions.clear();
    CHECK(tracing.shader_resource(*structure).value == 0);
    CHECK(tracing.address(*structure).value == 0);
    CHECK(tracing.size(*structure) == 0);
    CHECK(tracing.compacted_size(*structure) == 0);
    tracing.destroy(*structure); // a no-op
    CHECK(tracing.size(*while_pending) == 4096);
    CHECK(tracing.size(*after) == 4096);
#ifndef NDEBUG
    CHECK(assertions.count() == 5);
    CHECK(assertions.contains("ray_tracing::shader_resource: stale or invalid acceleration structure handle"));
    CHECK(assertions.contains("destroy: stale or invalid acceleration structure handle"));
#endif
    CHECK(tracing.address(acceleration_structure_handle{}).value == 0); // a default handle too

    tracing.destroy(*while_pending);
    tracing.destroy(*after);
}

TEST_CASE("write_instances produces the D3D12 instance layout", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface;
    require_tier_1_1(hardware_interface);
    ray_tracing tracing{ *hardware_interface };

    const auto first = tracing.create(4096, "first bottom level");
    const auto second = tracing.create(4096, "second bottom level");
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());

    const std::array<instance_description, 2> instances{
        instance_description{ .transform = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 },
                              .instance_id = 0x123456,
                              .mask = 0x81,
                              .bottom_level = *first },
        instance_description{ .instance_id = maximum_instance_id, .bottom_level = *second },
    };
    alignas(instance_alignment) std::array<std::byte, 3 * instance_size> destination{};
    std::ranges::fill(destination, std::byte{ 0xCD });

    REQUIRE(tracing.write_instances(instances, destination).has_value());

    // Per instance: 12 f32 row-major, then u32 (id in bits 0–23, mask in 24–31), u32 (hit group 0, flags 0), u64
    const std::byte* const bytes = destination.data();
    for (std::size_t element = 0; element < 12; ++element)
    {
        CHECK(load<float>(bytes + element * 4) == static_cast<float>(element + 1));
    }
    CHECK(load<std::uint32_t>(bytes + 48) == (0x123456u | (0x81u << 24)));
    CHECK(load<std::uint32_t>(bytes + 52) == 0);
    CHECK(load<std::uint64_t>(bytes + 56) == tracing.address(*first).value);

    const std::byte* const next = bytes + instance_size;
    constexpr std::array<float, 12> identity{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    for (std::size_t element = 0; element < 12; ++element)
    {
        CHECK(load<float>(next + element * 4) == identity[element]);
    }
    CHECK(load<std::uint32_t>(next + 48) == (maximum_instance_id | (0xFFu << 24)));
    CHECK(load<std::uint32_t>(next + 52) == 0);
    CHECK(load<std::uint64_t>(next + 56) == tracing.address(*second).value);

    // The third slot is untouched
    CHECK(
        std::ranges::all_of(
            std::span{ destination }.subspan(2 * instance_size),
            [](const std::byte value) { return value == std::byte{ 0xCD }; }));

    SECTION("refusals write nothing")
    {
        std::ranges::fill(destination, std::byte{ 0xAB });
        const auto refused = [&](const std::span<const instance_description> refused_instances,
                                 const std::span<std::byte> refused_destination,
                                 const error_kind kind,
                                 const std::string_view message)
        {
            INFO(message);
            const auto written = tracing.write_instances(refused_instances, refused_destination);
            REQUIRE_FALSE(written.has_value());
            CHECK(is_error(written.error(), kind));
            CHECK(written.error().message.contains(message));
            CHECK(std::ranges::all_of(destination, [](const std::byte value) { return value == std::byte{ 0xAB }; }));
        };

        refused(
            instances,
            std::span{ destination }.first(2 * instance_size - 1),
            error_kind::invalid_argument,
            "2 instances need 128 bytes, the destination has 127");
        refused(
            instances,
            std::span{ destination }.subspan(8, 2 * instance_size),
            error_kind::invalid_argument,
            "isn't 16-byte aligned");

        std::array<instance_description, 2> too_large = instances;
        too_large[1].instance_id = maximum_instance_id + 1;
        refused(too_large, destination, error_kind::invalid_argument, "instance 1 has id 16777216");

        const auto stale = tracing.create(4096, "stale");
        REQUIRE(stale.has_value());
        tracing.destroy(*stale);
        std::array<instance_description, 2> with_stale = instances;
        with_stale[1].bottom_level = *stale;
        refused(with_stale, destination, error_kind::invalid_handle, "instance 1 has a stale or invalid bottom-level");
        with_stale[1].bottom_level = {};
        refused(with_stale, destination, error_kind::invalid_handle, "instance 1 has a stale or invalid bottom-level");
    }

    SECTION("no instances")
    {
        CHECK(tracing.write_instances({}, {}).has_value());
    }

    tracing.destroy(*first);
    tracing.destroy(*second);
}

// --- 17.3: builds, compaction and barriers ---

namespace
{
    render_hardware_interface_configuration with_gpu_validation()
    {
        render_hardware_interface_configuration configuration;
        configuration.debug.gpu_based_validation = true;
        return configuration;
    }

    compute_command_list acquire_compute(avis::tests::test_rhi& hardware_interface, const std::string_view name)
    {
        auto list = command_lists{ *hardware_interface }.acquire<queue_type::compute>(name);
        REQUIRE(list.has_value());
        return std::move(*list);
    }

    void submit_and_wait(avis::tests::test_rhi& hardware_interface, compute_command_list& list)
    {
        auto point = queue<queue_type::compute>{ *hardware_interface }.submit(std::span{ &list, 1 });
        REQUIRE(point.has_value());
        hardware_interface.wait_for(*point);
    }

    // The fixture fails a test on debug-layer errors; the builds must not cause warnings either
    void check_no_debug_layer_warnings(avis::tests::test_rhi& hardware_interface)
    {
        for (const std::string& line : hardware_interface.log().lines())
        {
            INFO(line);
            CHECK_FALSE(line.starts_with("[warning]"));
        }
    }

    std::uint64_t round_up(const std::uint64_t size)
    {
        return (size + acceleration_structure_alignment - 1) / acceleration_structure_alignment *
               acceleration_structure_alignment;
    }

    void barrier(compute_recorder& recorder, const access_state& before, const access_state& after)
    {
        const global_barrier entry{ .before = before, .after = after };
        recorder.barrier(std::span{ &entry, 1 }, {}, {});
    }

    // A quad's BLAS and a TLAS of two instances of it, with their scratch and instance buffers
    struct two_level_scene
    {
        resources& memory;
        ray_tracing& tracing;
        quad_geometry quad;
        avis::flags<build_flags> bottom_flags;
        avis::flags<build_flags> top_flags;
        build_sizes bottom_sizes;
        build_sizes top_sizes;
        acceleration_structure_handle bottom_level;
        acceleration_structure_handle top_level;
        buffer_handle scratch; // the BLAS's area first, then the TLAS's
        buffer_handle instances; // upload, two packed instances

        two_level_scene(
            resources& resource_view,
            ray_tracing& tracing_view,
            const avis::flags<build_flags> bottom,
            const avis::flags<build_flags> top) :
            memory{ resource_view },
            tracing{ tracing_view },
            quad{ make_quad(resource_view) },
            bottom_flags{ bottom },
            top_flags{ top }
        {
            bottom_sizes = tracing.sizes(bottom_description());
            // The instance buffer doesn't exist yet, and sizes don't depend on its address
            top_sizes = tracing.sizes(top_level_description{ .instance_count = 2, .flags = top_flags });
            auto created_bottom = tracing.create(bottom_sizes.result, "quad BLAS");
            auto created_top = tracing.create(top_sizes.result, "two-instance TLAS");
            REQUIRE(created_bottom.has_value());
            REQUIRE(created_top.has_value());
            bottom_level = *created_bottom;
            top_level = *created_top;

            const std::uint64_t scratch_size = std::max(bottom_sizes.scratch, bottom_sizes.update_scratch) +
                                               std::max(top_sizes.scratch, top_sizes.update_scratch);
            auto created_scratch = memory.create_buffer(
                { .size = scratch_size, .usage = buffer_usage::unordered_access, .debug_name = "scratch" });
            auto created_instances = memory.create_buffer(
                { .size = 2 * instance_size,
                  .usage = buffer_usage::shader_resource,
                  .memory = memory_type::upload,
                  .debug_name = "instances" });
            REQUIRE(created_scratch.has_value());
            REQUIRE(created_instances.has_value());
            scratch = *created_scratch;
            instances = *created_instances;
            write(0.0f);
        }

        ~two_level_scene()
        {
            tracing.destroy(top_level);
            tracing.destroy(bottom_level);
            memory.destroy(scratch);
            memory.destroy(instances);
            memory.destroy(quad.buffer);
        }

        two_level_scene(const two_level_scene&) = delete;
        two_level_scene& operator=(const two_level_scene&) = delete;

        bottom_level_description bottom_description() const
        {
            return { .geometries = std::span{ &quad.geometry, 1 }, .flags = bottom_flags };
        }

        top_level_description top_description() const
        {
            return { .instances = memory.buffer_address(instances), .instance_count = 2, .flags = top_flags };
        }

        gpu_address bottom_scratch() const
        {
            return memory.buffer_address(scratch);
        }

        gpu_address top_scratch() const
        {
            return { memory.buffer_address(scratch).value +
                     std::max(bottom_sizes.scratch, bottom_sizes.update_scratch) };
        }

        // Two instances of the quad, the second `shift` metres further along x than its place 2 m along it
        void write(const float shift, std::optional<acceleration_structure_handle> bottom = {})
        {
            const acceleration_structure_handle used = bottom.value_or(bottom_level);
            const std::array<instance_description, 2> packed{
                instance_description{ .instance_id = 10, .mask = 0x01, .bottom_level = used },
                instance_description{ .transform = { 1, 0, 0, 2 + shift, 0, 1, 0, 0, 0, 0, 1, 0 },
                                      .instance_id = 11,
                                      .mask = 0x02,
                                      .bottom_level = used },
            };
            REQUIRE(tracing.write_instances(packed, memory.mapped_bytes(instances)).has_value());
        }

        // The BLAS, a barrier, the TLAS that reads it, and a barrier into compute reads
        void record_builds(compute_recorder& recorder) const
        {
            recorder.build(bottom_level, bottom_description(), bottom_scratch());
            barrier(
                recorder,
                access_states::acceleration_structure_build,
                access_states::acceleration_structure_build_input);
            recorder.build(top_level, top_description(), top_scratch());
            barrier(
                recorder,
                access_states::acceleration_structure_build,
                access_states::acceleration_structure_compute_read);
        }
    };
} // namespace

TEST_CASE("a BLAS and a TLAS build in one list under GPU-based validation", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface{ with_gpu_validation() };
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources,
                           tracing,
                           build_flags::prefer_fast_trace | build_flags::allow_compaction,
                           build_flags::prefer_fast_trace };

    compute_command_list list = acquire_compute(hardware_interface, "two-level build");
    scene.record_builds(list);
    // The BLAS's compacted size, written after a barrier that lets the post-build info read it
    CHECK(tracing.compacted_size(scene.bottom_level) == 0); // none recorded yet
    barrier(list, access_states::acceleration_structure_build, access_states::acceleration_structure_postbuild_source);
    list.write_compacted_size(scene.bottom_level);
    submit_and_wait(hardware_interface, list);

    const std::uint64_t compacted = tracing.compacted_size(scene.bottom_level);
    CHECK(compacted > 0);
    CHECK(compacted <= scene.bottom_sizes.result);
    CHECK(tracing.compacted_size(scene.top_level) == 0); // never written
    check_no_debug_layer_warnings(hardware_interface);
}

TEST_CASE("compaction gives a smaller structure that builds into a TLAS", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface{ with_gpu_validation() };
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources,
                           tracing,
                           build_flags::prefer_fast_trace | build_flags::allow_compaction,
                           build_flags::prefer_fast_trace };

    compute_command_list first = acquire_compute(hardware_interface, "build and size");
    scene.record_builds(first);
    barrier(first, access_states::acceleration_structure_build, access_states::acceleration_structure_postbuild_source);
    first.write_compacted_size(scene.bottom_level);
    submit_and_wait(hardware_interface, first);
    const std::uint64_t compacted_size = tracing.compacted_size(scene.bottom_level);
    REQUIRE(compacted_size > 0);

    const auto compacted = tracing.create(round_up(compacted_size), "compacted BLAS");
    REQUIRE(compacted.has_value());
    CHECK(tracing.size(*compacted) <= scene.bottom_sizes.result);

    // Compact, size the copy, then build the TLAS again over the compacted BLAS
    compute_command_list second = acquire_compute(hardware_interface, "compact");
    second.compact(*compacted, scene.bottom_level);
    barrier(
        second,
        access_states::acceleration_structure_copy_destination,
        access_states::acceleration_structure_postbuild_source);
    second.write_compacted_size(*compacted);
    barrier(
        second,
        access_states::acceleration_structure_copy_destination,
        access_states::acceleration_structure_build_input);
    scene.write(0.0f, *compacted);
    second.build(scene.top_level, scene.top_description(), scene.top_scratch());
    barrier(second, access_states::acceleration_structure_build, access_states::acceleration_structure_compute_read);
    submit_and_wait(hardware_interface, second);

    CHECK(tracing.compacted_size(*compacted) > 0);
    CHECK(tracing.compacted_size(*compacted) <= compacted_size);
    tracing.destroy(*compacted);
    check_no_debug_layer_warnings(hardware_interface);
}

TEST_CASE("update builds refit a BLAS and a TLAS in place", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface{ with_gpu_validation() };
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources, tracing, build_flags::allow_update, build_flags::allow_update };

    compute_command_list first = acquire_compute(hardware_interface, "first build");
    scene.record_builds(first);
    submit_and_wait(hardware_interface, first);

    // Moved vertices (the quad raised by 1 m) and a moved instance, updated in place
    const std::span<std::byte> vertices = resources.mapped_bytes(scene.quad.buffer);
    for (std::size_t vertex = 0; vertex < 4; ++vertex)
    {
        constexpr float raised = 1.0f;
        std::memcpy(vertices.data() + vertex * 12 + 8, &raised, sizeof(raised));
    }
    scene.write(3.0f);

    compute_command_list update = acquire_compute(hardware_interface, "update");
    barrier(update, access_states::acceleration_structure_compute_read, access_states::acceleration_structure_build);
    update.build(scene.bottom_level, scene.bottom_description(), scene.bottom_scratch(), scene.bottom_level);
    barrier(update, access_states::acceleration_structure_build, access_states::acceleration_structure_build_input);
    update.build(scene.top_level, scene.top_description(), scene.top_scratch(), scene.top_level);
    barrier(update, access_states::acceleration_structure_build, access_states::acceleration_structure_compute_read);
    submit_and_wait(hardware_interface, update);

    // An update from one structure into another of the same size
    const auto copy = tracing.create(scene.top_sizes.result, "updated copy");
    REQUIRE(copy.has_value());
    compute_command_list into_other = acquire_compute(hardware_interface, "update into another");
    into_other.build(*copy, scene.top_description(), scene.top_scratch(), scene.top_level);
    barrier(
        into_other, access_states::acceleration_structure_build, access_states::acceleration_structure_compute_read);
    submit_and_wait(hardware_interface, into_other);
    tracing.destroy(*copy);
    check_no_debug_layer_warnings(hardware_interface);
}

TEST_CASE("acceleration-structure recording calls refuse misuse", "[rhi][raytracing]")
{
    avis::tests::recorded_assertions assertions;
    avis::tests::test_rhi hardware_interface;
    require_tier_1_1(hardware_interface);
    hardware_interface.accept_errors(); // every refusal asserts or logs
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources, tracing, build_flags::prefer_fast_trace, build_flags::prefer_fast_trace };

    const auto undersized = tracing.create(256, "too small");
    REQUIRE(undersized.has_value());
    const auto stale = tracing.create(256, "stale");
    REQUIRE(stale.has_value());
    tracing.destroy(*stale);

    compute_command_list list = acquire_compute(hardware_interface, "misuse");
    const auto refused = [&](const std::string_view message, const auto& record)
    {
        INFO(message);
        assertions.clear();
        record();
        CHECK(assertions.count() == 1);
        CHECK(assertions.contains(message));
    };

    refused(
        "isn't a non-null multiple of 256", [&] { list.build(scene.bottom_level, scene.bottom_description(), {}); });
    refused(
        "isn't a non-null multiple of 256",
        [&] { list.build(scene.bottom_level, scene.bottom_description(), { scene.bottom_scratch().value + 128 }); });
    top_level_description misaligned = scene.top_description();
    misaligned.instances.value += 8;
    refused("the instance address", [&] { list.build(scene.top_level, misaligned, scene.top_scratch()); });
    refused(
        "an update needs build_flags::allow_update",
        [&]
        { list.build(scene.bottom_level, scene.bottom_description(), scene.bottom_scratch(), scene.bottom_level); });
    refused(
        "stale or invalid acceleration structure handle",
        [&] { list.build(*stale, scene.bottom_description(), scene.bottom_scratch()); });
    refused(
        "compact: the target and the source are the same structure",
        [&] { list.compact(scene.bottom_level, scene.bottom_level); });
    refused(
        "write_compacted_size: stale or invalid acceleration structure handle",
        [&] { list.write_compacted_size(*stale); });
#ifndef NDEBUG
    // A thousand instances need more than 256 bytes on every driver (WARP fits the quad's BLAS in 256). The check
    // refuses before the native call, so the instance buffer holding two doesn't matter.
    top_level_description many = scene.top_description();
    many.instance_count = 1000;
    REQUIRE(tracing.sizes(many).result > 256);
    refused(
        "'too small' has 256 bytes, the description needs",
        [&] { list.build(*undersized, many, scene.top_scratch()); });
#endif

    // Nothing was recorded, so the list submits clean
    submit_and_wait(hardware_interface, list);
    tracing.destroy(*undersized);
}

TEST_CASE("post-build slots come back when a structure is released", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface;
    require_tier_1_1(hardware_interface);
    ray_tracing tracing{ *hardware_interface };
    const d3d12::acceleration_structure_manager& manager = hardware_interface->state().acceleration_structures();
    const std::uint32_t free_before = manager.free_postbuild_slots();
    CHECK(free_before == d3d12::acceleration_structure_manager::maximum_structures);

    const auto first = tracing.create(256, "first");
    const auto second = tracing.create(256, "second");
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(manager.free_postbuild_slots() == free_before - 2);
    const auto offset = [&](const acceleration_structure_handle handle)
    { return d3d12::acceleration_structure_manager::postbuild_offset(*manager.find(handle)); };
    CHECK(offset(*first) == 0);
    CHECK(offset(*second) == 8);

    tracing.destroy(*first);
    CHECK(manager.free_postbuild_slots() == free_before - 2); // deferred, like its memory
    hardware_interface->wait_idle();
    CHECK(manager.free_postbuild_slots() == free_before - 1);

    const auto third = tracing.create(256, "third");
    REQUIRE(third.has_value());
    CHECK(offset(*third) == 0); // the lowest free slot
    tracing.destroy(*second);
    tracing.destroy(*third);
}

// --- 17.4: inline ray queries in a compute shader ---

namespace
{
    // One ray as ray_query_test.cs.hlsl reads it
    struct test_ray
    {
        std::array<float, 3> origin{};
        std::uint32_t mask = 0xFF;
        std::array<float, 3> direction{ 0, 0, -1 };
        float t_max = 1000.0f;
    };
    static_assert(sizeof(test_ray) == 32);

    // One result as the shader writes it
    struct ray_hit
    {
        float t = 0;
        std::uint32_t instance_id = 0;
        std::uint32_t primitive_index = 0;
        std::uint32_t hit = 0;
    };
    static_assert(sizeof(ray_hit) == 16);

    constexpr std::uint32_t no_id = 0xFFFF'FFFF;
    constexpr ray_hit miss{ -1.0f, no_id, no_id, 0 };

    constexpr ray_hit hit_of(const float t, const std::uint32_t instance_id, const std::uint32_t primitive_index)
    {
        return { t, instance_id, primitive_index, 1 };
    }

    // The ray-query pipeline and buffers for up to `capacity` rays: the rays in upload memory, the hits in a UAV
    // buffer copied into readback memory
    struct ray_query_kit
    {
        static constexpr std::uint32_t capacity = 64;

        resources& memory;
        compute_pipeline_handle pipeline;
        buffer_handle rays;
        buffer_handle hits;
        buffer_handle readback;

        ray_query_kit(avis::tests::test_rhi& hardware_interface, resources& resource_view) : memory{ resource_view }
        {
            pipelines pipeline_view{ *hardware_interface };
            const std::array parameters{ root_parameter{
                .kind = root_parameter_kind::constants, .shader_register = 0, .constant_count = 4 } };
            const auto signature =
                pipeline_view.create_root_signature({ .parameters = parameters, .debug_name = "ray query" });
            REQUIRE(signature.has_value());
            const auto created = pipeline_view.create_pipeline(
                compute_pipeline_description{ .root_signature = *signature,
                                              .compute_shader = std::as_bytes(std::span{ rhi_test_ray_query_shader }),
                                              .debug_name = "ray query" });
            REQUIRE(created.has_value());
            pipeline = *created;

            const auto created_rays = memory.create_buffer(
                { .size = capacity * sizeof(test_ray),
                  .usage = buffer_usage::shader_resource,
                  .memory = memory_type::upload,
                  .debug_name = "rays" });
            const auto created_hits = memory.create_buffer(
                { .size = capacity * sizeof(ray_hit),
                  .usage = buffer_usage::unordered_access | buffer_usage::copy_source,
                  .debug_name = "hits" });
            const auto created_readback = memory.create_buffer(
                { .size = capacity * sizeof(ray_hit),
                  .usage = buffer_usage::copy_destination,
                  .memory = memory_type::readback,
                  .debug_name = "hits readback" });
            REQUIRE(created_rays.has_value());
            REQUIRE(created_hits.has_value());
            REQUIRE(created_readback.has_value());
            rays = *created_rays;
            hits = *created_hits;
            readback = *created_readback;
        }

        ~ray_query_kit()
        {
            memory.destroy(rays);
            memory.destroy(hits);
            memory.destroy(readback);
        }

        ray_query_kit(const ray_query_kit&) = delete;
        ray_query_kit& operator=(const ray_query_kit&) = delete;

        // Traces `traced` against `top_level`, which a finished list built and left in compute reads
        std::vector<ray_hit> trace(
            avis::tests::test_rhi& hardware_interface,
            const ray_tracing& tracing,
            const acceleration_structure_handle top_level,
            const std::span<const test_ray> traced)
        {
            REQUIRE(traced.size() <= capacity);
            const auto count = static_cast<std::uint32_t>(traced.size());
            std::memcpy(memory.mapped_bytes(rays).data(), traced.data(), traced.size_bytes());

            compute_command_list list = acquire_compute(hardware_interface, "ray queries");
            list.set_pipeline(pipeline);
            const std::array<std::uint32_t, 4> constants{
                tracing.shader_resource(top_level).value, memory.srv(rays).value, memory.uav(hits).value, count
            };
            list.set_root_constants(0, constants);
            list.dispatch((count + 63) / 64, 1, 1);
            const std::array barriers{ buffer_barrier{
                .buffer = hits,
                .before = { pipeline_synchronization::compute_shading, resource_access::unordered_access },
                .after = { pipeline_synchronization::copy, resource_access::copy_source } } };
            list.barrier({}, barriers, {});
            list.copy_buffer(readback, 0, hits, 0, count * sizeof(ray_hit));
            submit_and_wait(hardware_interface, list);

            std::vector<ray_hit> results(count);
            std::memcpy(results.data(), memory.mapped_bytes(readback).data(), count * sizeof(ray_hit));
            return results;
        }
    };

    void check_hits(const std::span<const ray_hit> actual, const std::span<const ray_hit> expected)
    {
        REQUIRE(actual.size() == expected.size());
        for (std::size_t index = 0; index < actual.size(); ++index)
        {
            INFO(std::format("ray {}", index));
            CHECK(actual[index].hit == expected[index].hit);
            CHECK(actual[index].instance_id == expected[index].instance_id);
            CHECK(actual[index].primitive_index == expected[index].primitive_index);
            CHECK(std::abs(actual[index].t - expected[index].t) <= 1e-5f);
        }
    }

    // A ray from `origin` to `target`, ending 1 m past it
    test_ray ray_towards(const std::array<float, 3> origin, const std::array<float, 3> target, const std::uint32_t mask)
    {
        const std::array<float, 3> delta{ target[0] - origin[0], target[1] - origin[1], target[2] - origin[2] };
        const float length = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
        return { .origin = origin,
                 .mask = mask,
                 .direction = { delta[0] / length, delta[1] / length, delta[2] / length },
                 .t_max = length + 1.0f };
    }

    // The two-level scene (17.3): instance 10 is the unit quad at x 0…1 (mask 1), instance 11 the same at x 2…3
    // (mask 2), both in z = 0. Triangle 0 is below the quad's diagonal (y < x), triangle 1 above it.
    std::vector<test_ray> known_rays(const std::uint32_t mask = 0xFF)
    {
        return {
            { .origin = { 0.75f, 0.25f, 5 }, .mask = mask },
            { .origin = { 0.25f, 0.75f, 3 }, .mask = mask },
            { .origin = { 2.75f, 0.25f, 4 }, .mask = mask },
            { .origin = { 2.25f, 0.75f, 2.5f }, .mask = mask },
            { .origin = { 0.75f, 0.25f, -2 }, .mask = mask, .direction = { 0, 0, 1 } }, // from below
            ray_towards({ 0.25f, 0.25f, 2 }, { 2.75f, 0.25f, 0 }, mask), // slanted, over the first instance
        };
    }

    // What known_rays hit: rays 0, 1 and 4 the first instance, rays 2, 3 and 5 the second
    std::vector<ray_hit> known_hits()
    {
        return { hit_of(5, 10, 0),    hit_of(3, 10, 1), hit_of(4, 11, 0),
                 hit_of(2.5f, 11, 1), hit_of(2, 10, 0), hit_of(std::sqrt(2.5f * 2.5f + 2.0f * 2.0f), 11, 0) };
    }

    // Rays that hit nothing whatever the mask
    std::vector<test_ray> missing_rays()
    {
        return {
            { .origin = { 1.5f, 0.5f, 5 } }, // between the instances
            { .origin = { 3.5f, 0.5f, 5 } }, // past the second
            { .origin = { 0.75f, 0.25f, 5 }, .direction = { 0, 0, 1 } }, // away from the first
            { .origin = { 0.75f, 0.25f, 5 }, .t_max = 4.0f }, // stops short of it
        };
    }

    // Builds the scene's BLAS and TLAS in one list, which leaves the TLAS in compute reads
    void build_scene(avis::tests::test_rhi& hardware_interface, const two_level_scene& scene)
    {
        compute_command_list list = acquire_compute(hardware_interface, "scene build");
        scene.record_builds(list);
        submit_and_wait(hardware_interface, list);
    }
} // namespace

TEST_CASE("inline ray queries hit the two-instance TLAS where expected", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface{ with_gpu_validation() };
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources, tracing, build_flags::prefer_fast_trace, build_flags::prefer_fast_trace };
    ray_query_kit kit{ hardware_interface, resources };
    build_scene(hardware_interface, scene);

    SECTION("known rays hit at the expected distances, instances and triangles")
    {
        check_hits(kit.trace(hardware_interface, tracing, scene.top_level, known_rays()), known_hits());
    }
    SECTION("rays that miss report no hit")
    {
        const std::vector<test_ray> rays = missing_rays();
        const std::vector<ray_hit> expected(rays.size(), miss);
        check_hits(kit.trace(hardware_interface, tracing, scene.top_level, rays), expected);
    }
    SECTION("a mask that excludes an instance never hits it")
    {
        const auto masked = [](const std::uint32_t kept_instance)
        {
            std::vector<ray_hit> expected = known_hits();
            for (ray_hit& hit : expected)
            {
                if (hit.instance_id != kept_instance)
                {
                    hit = miss;
                }
            }
            return expected;
        };
        check_hits(kit.trace(hardware_interface, tracing, scene.top_level, known_rays(0x01)), masked(10));
        check_hits(kit.trace(hardware_interface, tracing, scene.top_level, known_rays(0x02)), masked(11));
        check_hits(kit.trace(hardware_interface, tracing, scene.top_level, known_rays(0x04)), masked(no_id));
        check_hits(kit.trace(hardware_interface, tracing, scene.top_level, known_rays(0x00)), masked(no_id));
    }
    check_no_debug_layer_warnings(hardware_interface);
}

TEST_CASE("inline ray queries see a TLAS updated in place", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface{ with_gpu_validation() };
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources, tracing, build_flags::allow_update, build_flags::allow_update };
    ray_query_kit kit{ hardware_interface, resources };
    build_scene(hardware_interface, scene);

    // The second instance moved 3 m further along x
    scene.write(3.0f);
    compute_command_list update = acquire_compute(hardware_interface, "update");
    barrier(update, access_states::acceleration_structure_compute_read, access_states::acceleration_structure_build);
    update.build(scene.top_level, scene.top_description(), scene.top_scratch(), scene.top_level);
    barrier(update, access_states::acceleration_structure_build, access_states::acceleration_structure_compute_read);
    submit_and_wait(hardware_interface, update);

    const std::array<test_ray, 3> rays{
        test_ray{ .origin = { 0.75f, 0.25f, 5 } }, // the first instance stayed
        test_ray{ .origin = { 2.75f, 0.25f, 4 } }, // where the second was
        test_ray{ .origin = { 5.75f, 0.25f, 4 } }, // where it is now
    };
    const std::array<ray_hit, 3> expected{ hit_of(5, 10, 0), miss, hit_of(4, 11, 0) };
    check_hits(kit.trace(hardware_interface, tracing, scene.top_level, rays), expected);
    check_no_debug_layer_warnings(hardware_interface);
}

TEST_CASE("a TLAS over a compacted BLAS traces the same hits", "[rhi][raytracing]")
{
    avis::tests::test_rhi hardware_interface{ with_gpu_validation() };
    require_tier_1_1(hardware_interface);
    resources resources{ *hardware_interface };
    ray_tracing tracing{ *hardware_interface };
    two_level_scene scene{ resources,
                           tracing,
                           build_flags::prefer_fast_trace | build_flags::allow_compaction,
                           build_flags::prefer_fast_trace };
    ray_query_kit kit{ hardware_interface, resources };

    std::vector<test_ray> rays = known_rays();
    const std::vector<test_ray> misses = missing_rays();
    rays.insert(rays.end(), misses.begin(), misses.end());
    std::vector<ray_hit> expected = known_hits();
    expected.resize(rays.size(), miss);

    compute_command_list first = acquire_compute(hardware_interface, "build and size");
    scene.record_builds(first);
    barrier(first, access_states::acceleration_structure_build, access_states::acceleration_structure_postbuild_source);
    first.write_compacted_size(scene.bottom_level);
    submit_and_wait(hardware_interface, first);
    const std::vector<ray_hit> original = kit.trace(hardware_interface, tracing, scene.top_level, rays);
    check_hits(original, expected);

    const std::uint64_t compacted_size = tracing.compacted_size(scene.bottom_level);
    REQUIRE(compacted_size > 0);
    const auto compacted = tracing.create(round_up(compacted_size), "compacted BLAS");
    REQUIRE(compacted.has_value());

    // Compact, then build the TLAS again with both instances over the compacted BLAS
    compute_command_list second = acquire_compute(hardware_interface, "compact and rebuild");
    barrier(
        second,
        access_states::acceleration_structure_postbuild_source,
        access_states::acceleration_structure_copy_source);
    second.compact(*compacted, scene.bottom_level);
    barrier(
        second,
        access_states::acceleration_structure_copy_destination,
        access_states::acceleration_structure_build_input);
    scene.write(0.0f, *compacted);
    second.build(scene.top_level, scene.top_description(), scene.top_scratch());
    barrier(second, access_states::acceleration_structure_build, access_states::acceleration_structure_compute_read);
    submit_and_wait(hardware_interface, second);

    check_hits(kit.trace(hardware_interface, tracing, scene.top_level, rays), original);
    tracing.destroy(*compacted);
    check_no_debug_layer_warnings(hardware_interface);
}
