// The World's start-up (docs/tasks/19-world.md §19.2): the gpu_report describe sends, gpu.adapter's resolution, and
// world_root starting and stopping on the development GPU and on WARP, with its shaders. The service's own cases
// (19.3) join them here.

#include "helpers/log_capture.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/world_configuration.h"
#include "world/world_root.h"

#include "avis/io/error.h"
#include "avis/rhi/error.h"
#include "avis/rhi/render_hardware_interface.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace avis::world;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;
namespace protocol = avis::network::protocol::world;

namespace
{
    world_root_options test_options()
    {
        return { .shader_directory = AVIS_TEST_WORLD_SHADER_DIRECTORY, .debug_layer = true };
    }

    // The "rhi" logger's errors and warnings (a D3D12 validation message included) while a world_root lives and dies
    std::vector<std::string> problems(const avis::tests::log_capture& capture)
    {
        std::vector<std::string> found;
        for (const std::string& line : capture.lines())
        {
            if (line.starts_with("[error]") || line.starts_with("[critical]"))
            {
                found.push_back(line);
            }
        }
        return found;
    }

    std::optional<avis::rhi::adapter_description> warp()
    {
        const auto adapters = avis::rhi::enumerate_adapters(true);
        if (!adapters)
        {
            return std::nullopt;
        }
        const auto found = std::ranges::find_if(
            *adapters, [](const avis::rhi::adapter_description& adapter) { return adapter.software_adapter; });
        return found == adapters->end() ? std::nullopt : std::optional{ *found };
    }

    const std::vector<avis::rhi::adapter_description> listed_adapters{
        { .name = "NVIDIA GeForce RTX 4080", .luid = { .low = 0x1a2b3, .high = 0 } },
        { .name = "AMD Radeon RX 7900", .luid = { .low = 0x55, .high = 1 } },
        { .name = "Microsoft Basic Render Driver", .luid = { .low = 0x99, .high = 0 }, .software_adapter = true },
    };
} // namespace

TEST_CASE("the gpu report says which of the World's features the GPU has", "[world][unit]")
{
    avis::rhi::hardware_capabilities capabilities;
    capabilities.adapter_name = "Some GPU";

    SECTION("DXR 1.1: every feature")
    {
        capabilities.raytracing = avis::rhi::raytracing_tier::tier_1_1;
        const gpu_report report = make_gpu_report(capabilities);
        CHECK(report.features_ok());
        CHECK(report.missing.empty());
        const protocol::gpu_info info = report.to_protocol();
        CHECK(info.adapter_name == "Some GPU");
        CHECK(info.supported());
    }

    SECTION("without DXR 1.1 the report names what's missing")
    {
        for (const auto tier : { avis::rhi::raytracing_tier::none, avis::rhi::raytracing_tier::tier_1_0 })
        {
            capabilities.raytracing = tier;
            const gpu_report report = make_gpu_report(capabilities);
            CHECK_FALSE(report.features_ok());
            CHECK_FALSE(report.to_protocol().supported());
            CHECK(
                report.features == (protocol::gpu_features::shader_model_6_6 | protocol::gpu_features::bindless_tier_3 |
                                    protocol::gpu_features::enhanced_barriers));
            REQUIRE(report.missing.size() == 1);
            CHECK_THAT(report.missing[0], StartsWith("DXR 1.1 (ray tracing tier 1.1): the adapter has "));
            CHECK_THAT(report.missing[0], ContainsSubstring(std::string{ avis::rhi::to_string(tier) }));
        }
    }

    SECTION("no adapter passed the capability gate")
    {
        const gpu_report report = make_gpu_report(
            avis::rhi::make_error(avis::rhi::error_kind::unsupported_hardware, "no adapter has enhanced barriers"));
        CHECK(report.adapter_name.empty());
        CHECK(report.features == protocol::gpu_features::none);
        REQUIRE(report.missing.size() == 1);
        CHECK_THAT(report.missing[0], ContainsSubstring("no adapter has enhanced barriers"));
    }
}

TEST_CASE("gpu.adapter resolves to an adapter configuration", "[world][unit]")
{
    const auto automatic = resolve_adapter("auto", listed_adapters);
    REQUIRE(automatic);
    CHECK_FALSE(automatic->adapter);
    CHECK(automatic->preference == avis::rhi::adapter_preference::prefer_raytracing);
    CHECK_FALSE(automatic->allow_software_adapter);

    const auto by_luid = resolve_adapter("00000001:00000055", listed_adapters);
    REQUIRE(by_luid);
    CHECK(by_luid->adapter == avis::rhi::adapter_luid{ .low = 0x55, .high = 1 });
    CHECK(resolve_adapter("0:1A2B3", listed_adapters)->adapter == listed_adapters[0].luid);

    const auto by_name = resolve_adapter("rtx 40", listed_adapters);
    REQUIRE(by_name);
    CHECK(by_name->adapter == listed_adapters[0].luid);
    CHECK_FALSE(by_name->allow_software_adapter);

    // Named, WARP is allowed
    const auto software = resolve_adapter("Basic Render", listed_adapters);
    REQUIRE(software);
    CHECK(software->adapter == listed_adapters[2].luid);
    CHECK(software->allow_software_adapter);

    // The first match wins
    CHECK(resolve_adapter("r", listed_adapters)->adapter == listed_adapters[0].luid);

    const auto unknown = resolve_adapter("Intel Arc", listed_adapters);
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
    CHECK_THAT(
        unknown.error().message,
        StartsWith(
            "gpu.adapter: no adapter's name contains 'Intel Arc'; there are 'NVIDIA GeForce RTX 4080' "
            "(00000000:0001A2B3), 'AMD Radeon RX 7900' (00000001:00000055), 'Microsoft Basic Render Driver' "
            "(00000000:00000099, software)"));
    const auto missing_luid = resolve_adapter("00000002:00000001", listed_adapters);
    REQUIRE_FALSE(missing_luid);
    CHECK_THAT(missing_luid.error().message, StartsWith("gpu.adapter: no adapter has the LUID 00000002:00000001"));
    CHECK_THAT(resolve_adapter("x", {}).error().message, ContainsSubstring("there are none"));
}

TEST_CASE("the adapters are listed before any device exists", "[world][gpu]")
{
    const auto hardware = avis::rhi::enumerate_adapters();
    REQUIRE(hardware);
    CHECK(std::ranges::none_of(*hardware, &avis::rhi::adapter_description::software_adapter));
    const auto all = avis::rhi::enumerate_adapters(true);
    REQUIRE(all);
    CHECK(all->size() == hardware->size() + 1);
    REQUIRE(warp());
    CHECK(all->back().software_adapter);
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "world_root starts and stops on the development GPU", "[world][gpu]")
{
    const avis::tests::log_capture rhi_log{ "rhi" };
    {
        auto root = world_root::create(world_configuration{}, test_options());
        REQUIRE(root);
        REQUIRE((*root)->device() != nullptr);
        const gpu_report& report = (*root)->gpu();
        CHECK(report.adapter_name == (*root)->device()->capabilities().adapter_name);
        CHECK(
            report.features_ok() ==
            ((*root)->device()->capabilities().raytracing == avis::rhi::raytracing_tier::tier_1_1));
        CHECK(report.features_ok() == report.missing.empty());
        // No World shaders until the lidar's (19.12): the build deploys an empty manifest
        CHECK((*root)->shaders().size() == 0);
    }
    CHECK(problems(rhi_log).empty());
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "world_root starts and stops on WARP", "[world][gpu]")
{
    const auto software = warp();
    REQUIRE(software);
    world_configuration configuration;
    configuration.gpu.adapter = "Microsoft Basic Render Driver";

    const avis::tests::log_capture rhi_log{ "rhi" };
    {
        auto root = world_root::create(configuration, test_options());
        REQUIRE(root);
        REQUIRE((*root)->device() != nullptr);
        CHECK((*root)->device()->capabilities().software_adapter);
        CHECK((*root)->device()->capabilities().luid == software->luid);
        const gpu_report& report = (*root)->gpu();
        CHECK(report.adapter_name == software->name);
        // From task 17: Windows 11 build 26300's WARP has tier 1.1, so the missing-DXR case is the report's unit test
        // above
        CHECK(
            report.features_ok() ==
            ((*root)->device()->capabilities().raytracing == avis::rhi::raytracing_tier::tier_1_1));
    }
    CHECK(problems(rhi_log).empty());
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "world_root refuses a missing adapter or broken shaders", "[world][gpu]")
{
    SECTION("gpu.adapter names no adapter")
    {
        world_configuration configuration;
        configuration.gpu.adapter = "no such adapter, surely";
        const auto root = world_root::create(configuration, test_options());
        REQUIRE_FALSE(root);
        CHECK(root.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
        CHECK_THAT(root.error().message, StartsWith("gpu.adapter: no adapter's name contains"));
    }

    const avis::tests::temporary_directory directory;
    world_root_options options = test_options();
    options.shader_directory = directory.path();

    SECTION("a missing manifest is a startup error naming the directory")
    {
        const auto root = world_root::create(world_configuration{}, options);
        REQUIRE_FALSE(root);
        CHECK(avis::io::is_error(root.error(), avis::io::error_kind::not_found));
        CHECK_THAT(
            root.error().message,
            StartsWith(
                "the World's shaders could not be loaded: manifest.yaml not found in " +
                directory.path().generic_string() + "; was the World built and deployed with its shaders?"));
    }

    SECTION("a broken manifest is its parse error")
    {
        std::ofstream{ directory.file("manifest.yaml") } << "avis_shader_manifest: 2\nshaders: {}\n";
        const auto root = world_root::create(world_configuration{}, options);
        REQUIRE_FALSE(root);
        CHECK(root.error().domain == avis::error_domain::parse);
        CHECK_THAT(root.error().message, ContainsSubstring("manifest.yaml:2:10: shaders: "));
    }
}
