// Ray tracing in the RHI (docs/tasks/17-rhi-ray-tracing.md): the capability, require_raytracing and the adapter
// preference (17.1). The capability tests run on every adapter, WARP included; [raytracing] tests need tier 1.1.
// The WARP of Windows 11 build 26300 reports tier 1.1 too, so a refusal is tested when an adapter lacks it and through
// the gate's row otherwise.

#include "helpers/log_capture.h"
#include "helpers/rhi_fixture.h"

#include "avis/rhi/configuration.h"
#include "avis/rhi/d3d12/adapter_selector.h"
#include "avis/rhi/d3d12/capability_gate.h"
#include "avis/rhi/d3d12/com_ptr.h"
#include "avis/rhi/error.h"
#include "avis/rhi/render_hardware_interface.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <string>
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
