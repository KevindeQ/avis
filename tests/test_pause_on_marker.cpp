// Pause on marker (docs/tasks/14-simulation-core.md §14.5)

#include "avis/simulation/pause_on_marker.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace avis::simulation;

namespace
{
    constexpr std::array all_kinds{ marker_kind::contact_start,  marker_kind::contact_end,
                                    marker_kind::left_drivable,  marker_kind::entered_drivable,
                                    marker_kind::no_ground,      marker_kind::host_fault,
                                    marker_kind::warning,        marker_kind::sensor_degraded,
                                    marker_kind::sensor_no_data, marker_kind::privileged_use,
                                    marker_kind::model_event,    marker_kind::long_step };

    static_assert(all_kinds.size() == marker_kind_count);

    marker make_marker(const marker_kind kind, std::string name = {})
    {
        return { .kind = kind, .host_id = "host-a", .name = std::move(name), .message = {}, .step = 3 };
    }
} // namespace

TEST_CASE("pause_on_marker: kind names round-trip", "[simulation][unit]")
{
    for (const marker_kind kind : all_kinds)
    {
        const std::optional<marker_kind> parsed = marker_kind_from_string(to_string(kind));
        REQUIRE(parsed);
        CHECK(*parsed == kind);
    }
    CHECK(to_string(marker_kind::contact_start) == "contact_start");
    CHECK(to_string(marker_kind::long_step) == "long_step");
    CHECK_FALSE(marker_kind_from_string("Contact_Start"));
    CHECK_FALSE(marker_kind_from_string(""));
}

TEST_CASE("pause_on_marker: each kind matches", "[simulation][unit]")
{
    for (const marker_kind kind : all_kinds)
    {
        const std::vector<std::string> entries{ std::string{ to_string(kind) } };
        const auto set = pause_set::from_strings(entries);
        REQUIRE(set);
        CHECK(set->contains(kind));
        for (const marker_kind other : all_kinds)
        {
            CHECK(set->pauses(make_marker(other, "anything")) == (other == kind));
        }
    }
}

TEST_CASE("pause_on_marker: model events by name and by kind only", "[simulation][unit]")
{
    const marker replan = make_marker(marker_kind::model_event, "planner.replan");
    const marker brake = make_marker(marker_kind::model_event, "control.emergency_brake");

    SECTION("by kind only, any model event matches")
    {
        const std::vector<std::string_view> entries{ "model_event" };
        const auto set = pause_set::from_strings(entries);
        REQUIRE(set);
        CHECK(set->model_event_names.empty());
        CHECK(set->pauses(replan));
        CHECK(set->pauses(brake));
        CHECK(set->pauses(make_marker(marker_kind::model_event)));
    }
    SECTION("by name, only the listed names match")
    {
        const std::vector<std::string_view> entries{ "model_event:planner.replan", "contact_start" };
        const auto set = pause_set::from_strings(entries);
        REQUIRE(set);
        CHECK(set->contains(marker_kind::model_event));
        CHECK(set->model_event_names == std::vector<std::string>{ "planner.replan" });
        CHECK(set->pauses(replan));
        CHECK_FALSE(set->pauses(brake));
        CHECK(set->pauses(make_marker(marker_kind::contact_start)));
        // A contact's name isn't a model event name
        CHECK(set->pauses(make_marker(marker_kind::contact_start, "kerb")));
    }
    SECTION("names are listed once")
    {
        const std::vector<std::string_view> entries{ "model_event:a", "model_event:a", "model_event:b" };
        const auto set = pause_set::from_strings(entries);
        REQUIRE(set);
        CHECK(set->model_event_names == std::vector<std::string>{ "a", "b" });
    }
    SECTION("names win over model_event alone")
    {
        const std::vector<std::string_view> entries{ "model_event", "model_event:planner.replan" };
        const auto set = pause_set::from_strings(entries);
        REQUIRE(set);
        CHECK(set->pauses(replan));
        CHECK_FALSE(set->pauses(brake));
    }
}

TEST_CASE("pause_on_marker: matches returns the first matching marker in order", "[simulation][unit]")
{
    pause_set set;
    set.add(marker_kind::left_drivable).add(marker_kind::contact_start);

    const std::vector<marker> markers{ make_marker(marker_kind::warning, "w"),
                                       make_marker(marker_kind::contact_start, "obstacle"),
                                       make_marker(marker_kind::left_drivable, "l") };
    const std::optional<marker> found = set.matches(markers);
    REQUIRE(found);
    CHECK(*found == markers[1]);

    const std::vector<marker> none{ make_marker(marker_kind::warning), make_marker(marker_kind::no_ground) };
    CHECK_FALSE(set.matches(none));
    CHECK_FALSE(set.matches(std::span<const marker>{}));
    CHECK_FALSE(pause_set{}.matches(markers));
}

TEST_CASE("pause_on_marker: a scenario list replaces the configured one", "[simulation][unit]")
{
    const std::vector<std::string_view> configured_entries{ "contact_start", "host_fault" };
    const std::vector<std::string_view> scenario_entries{ "left_drivable" };
    const pause_set configured = pause_set::from_strings(configured_entries).value();
    const pause_set scenario = pause_set::from_strings(scenario_entries).value();

    CHECK(&pause_set::resolve(configured, std::nullopt) == &configured);

    const std::optional<pause_set> scenario_list = scenario;
    const pause_set& resolved = pause_set::resolve(configured, scenario_list);
    CHECK(resolved == scenario);
    CHECK_FALSE(resolved.contains(marker_kind::contact_start));
    CHECK(resolved.contains(marker_kind::left_drivable));

    // An empty scenario list replaces it too: nothing pauses (faults aside, which the tick controller handles)
    const std::optional<pause_set> empty_list = pause_set{};
    CHECK(pause_set::resolve(configured, empty_list).kinds.none());
}

TEST_CASE("pause_on_marker: an unknown kind is an error with the name", "[simulation][unit]")
{
    const std::vector<std::string> unknown{ "contact_start", "contact_begin" };
    const auto set = pause_set::from_strings(unknown);
    REQUIRE_FALSE(set);
    CHECK(set.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
    CHECK_THAT(set.error().message, Catch::Matchers::ContainsSubstring("'contact_begin'"));

    const std::vector<std::string> no_name{ "model_event:" };
    const auto empty = pause_set::from_strings(no_name);
    REQUIRE_FALSE(empty);
    CHECK_THAT(empty.error().message, Catch::Matchers::ContainsSubstring("'model_event:'"));

    const auto nothing = pause_set::from_strings(std::span<const std::string>{});
    REQUIRE(nothing);
    CHECK(nothing->kinds.none());
}
