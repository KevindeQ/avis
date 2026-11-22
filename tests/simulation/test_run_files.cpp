// The run-file structs (docs/tasks/15-scenario.md §15.2). Loading is covered by test_run_files_yaml.cpp (15.3); this
// file checks the defaults and the enumerations' names.

#include "avis/simulation/run_files.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <string_view>
#include <variant>

using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    template<typename T, std::size_t N>
    void check_names(const std::array<std::string_view, N>& names)
    {
        for (std::size_t i = 0; i < N; ++i)
        {
            const auto value = static_cast<T>(i);
            INFO(names[i]);
            CHECK(to_string(value) == names[i]);
            CHECK(from_string<T>(names[i]) == value);
        }
        CHECK_FALSE(from_string<T>("").has_value());
        CHECK_FALSE(from_string<T>("unknown").has_value());
        CHECK(to_string(static_cast<T>(N)) == "unknown");
    }
} // namespace

TEST_CASE("run files: enumerations have their file names", "[simulation][unit]")
{
    check_names<run_file_kind>(std::array<std::string_view, 3>{ "scenario", "world_setup", "host_setup" });
    check_names<lidar_color_mode>(std::array<std::string_view, 5>{ "intensity", "height", "ring", "label", "uniform" });
    check_names<camera_mode>(std::array<std::string_view, 2>{ "follow", "free_fly" });
    check_names<stationary_actors>(std::array<std::string_view, 2>{ "keep", "remove" });
    check_names<sensor_kind>(std::array<std::string_view, 3>{ "camera", "lidar", "gnss_imu" });
    check_names<pose_binding>(std::array<std::string_view, 2>{ "vehicle", "world" });

    // Names are case-sensitive, as in the files
    CHECK_FALSE(from_string<sensor_kind>("Lidar").has_value());
}

TEST_CASE("run files: type keys and schema versions", "[simulation][unit]")
{
    CHECK(type_key(run_file_kind::scenario) == "avis_scenario");
    CHECK(type_key(run_file_kind::world_setup) == "avis_world_setup");
    CHECK(type_key(run_file_kind::host_setup) == "avis_host_setup");
    CHECK(schema_version(run_file_kind::scenario) == 2);
    CHECK(schema_version(run_file_kind::world_setup) == 1);
    CHECK(schema_version(run_file_kind::host_setup) == 1);
}

TEST_CASE("run files: defaults follow 04's examples", "[simulation][unit]")
{
    const scenario s;
    CHECK(s.simulation.timestep == 20ms);
    CHECK(std::holds_alternative<recorded_duration>(s.simulation.duration));
    CHECK(s.simulation.time_scale == 1.0);
    CHECK_FALSE(s.world.hash.has_value());

    const host_entry host;
    CHECK(host.visibility_group == "shared");
    CHECK_FALSE(host.route.has_value());

    const visualization_settings v;
    CHECK(v.lidar.color_mode == lidar_color_mode::intensity);
    CHECK(v.lidar.point_size == 0.05);
    CHECK(std::holds_alternative<world_sun>(v.environment.sun));
    CHECK(v.environment.sky == "procedural");
    CHECK(v.camera.mode == camera_mode::follow);
    CHECK(v.camera.follow.offset == std::array{ -8.0, 0.0, 3.0 });
    CHECK(v.camera.follow.lag == 300ms);
    CHECK(v.layers.empty());
    CHECK(v.plots.empty());
    CHECK_FALSE(v.pause_on.has_value()); // workbench.yaml's list applies

    const world_setup w;
    CHECK(w.actors.recorded);
    CHECK(w.actors.stationary == stationary_actors::keep);
    CHECK(std::holds_alternative<automatic>(w.run_anchor));
    CHECK(std::holds_alternative<automatic>(w.active_radius));

    const host_setup h;
    CHECK(h.privileged.ideal_objects);
    CHECK(h.privileged.world_geometry);
    CHECK(h.actuation_delay == 0);
    CHECK_FALSE(h.vehicle.display_model.has_value());

    const sensor_entry sensor;
    CHECK(sensor.binding == pose_binding::vehicle);
    CHECK(sensor.mount == mount_pose{});
    CHECK_FALSE(sensor.rate_hz.has_value());
    CHECK(sensor.phase == 0ns);
    CHECK(sensor.parameters.empty());
}

TEST_CASE("run files: routes are named in either form", "[simulation][unit]")
{
    const route_definition pack = pack_route{ "recorded_drive" };
    const route_definition drawn = drawn_route{ "detour", { { 0, 0 }, { 40, 0 }, { 40, 30 } }, { 8, 5, 5 } };
    CHECK(route_name(pack) == "recorded_drive");
    CHECK(route_name(drawn) == "detour");

    // Aggregates compare by value, for the run document's undo (15.10)
    world_setup a;
    a.routes = { pack, drawn };
    world_setup b = a;
    CHECK(a == b);
    std::get<drawn_route>(b.routes[1]).speed_hints[0] = 9;
    CHECK(a != b);
}
