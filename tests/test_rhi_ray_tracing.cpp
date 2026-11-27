// Ray tracing in the RHI (docs/tasks/17-rhi-ray-tracing.md): the capability, require_raytracing and the adapter
// preference (17.1); the ray_tracing view, acceleration-structure handles and write_instances (17.2).
// The capability tests run on every adapter, WARP included; [raytracing] tests need tier 1.1.
// The WARP of Windows 11 build 26300 reports tier 1.1 too, so a refusal is tested when an adapter lacks it and through
// the gate's row otherwise.

#include "helpers/log_capture.h"
#include "helpers/recorded_assertions.h"
#include "helpers/rhi_fixture.h"
#include "helpers/rhi_waits.h"

#include "avis/rhi/completion_driver.h"
#include "avis/rhi/configuration.h"
#include "avis/rhi/d3d12/acceleration_structures.h"
#include "avis/rhi/d3d12/adapter_selector.h"
#include "avis/rhi/d3d12/capability_gate.h"
#include "avis/rhi/d3d12/com_ptr.h"
#include "avis/rhi/d3d12/device_state.h"
#include "avis/rhi/d3d12/lifetime_manager.h"
#include "avis/rhi/error.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/rhi/resources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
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
