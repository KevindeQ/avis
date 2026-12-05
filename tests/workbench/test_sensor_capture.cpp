// The capture and the lidar sensor check (docs/tasks/12-workbench.md §12.28): request_capture against the fake World
// over loopback sessions, which asks `capture` and fetches the payloads from the reply's keys, and capture_geometry,
// which turns the result into the helper's two chunks. The loop's side is in test_tick_loop.cpp.

#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "simulation/sensor_capture.h"
#include "simulation/zenoh_endpoints.h"

#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace protocol = avis::network::protocol;
namespace wh = avis::network::protocol::world_host;

using namespace avis::workbench::simulation;
using avis::tests::fake_world;
using avis::tests::fake_world_options;
using avis::threading::sync_wait_result;

namespace
{
    constexpr std::string_view session_id = "0123456789abcdef";

    wh::lidar_points points_of(std::vector<Eigen::Vector3f> positions)
    {
        wh::lidar_points points{ .encoding = wh::lidar_encoding::float32,
                                 .point_count = static_cast<std::uint32_t>(positions.size()) };
        points.positions = std::move(positions);
        return points;
    }

    // A World that captures lidars: two points in the sensor frame, and a recorded frame of one
    fake_world_options capturing_world()
    {
        fake_world_options options{ .world_id = "world-0" };
        options.capture_points = points_of({ { 1.0f, 0.0f, 0.0f }, { 0.0f, 2.0f, 0.0f } });
        wh::lidar_points recorded = points_of({ { 3.0f, 0.0f, 0.0f } });
        recorded.header.model = "recorded";
        options.recorded_points = std::move(recorded);
        return options;
    }

    // Turned 90° about z, 10 m along x and 2 m up
    protocol::pose sensor_pose()
    {
        return { .position = { 10.0, 0.0, 2.0 },
                 .orientation = Eigen::Quaternionf{
                     Eigen::AngleAxisf{ std::numbers::pi_v<float> / 2.0f, Eigen::Vector3f::UnitZ() } } };
    }
} // namespace

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "sensor capture: the World's capture is fetched from its keys, the recorded frame only when asked",
    "[workbench][network]")
{
    open_sessions(1, 0);
    fake_world the_world{ world(), capturing_world() };
    settle();

    auto made = make_world_endpoint(workbench(), { .session_id = std::string{ session_id } }, "world-0");
    REQUIRE(made);
    const std::shared_ptr<world_endpoint> endpoint{ std::move(*made) };
    const auto connected = sync_wait_result(endpoint->connect());
    REQUIRE(connected);
    REQUIRE(connected->status == protocol::connect_status::ok);

    SECTION("the sample alone, then with the recorded frame")
    {
        const auto captured =
            sync_wait_result(request_capture(endpoint, lidar_capture_request("vlp16", sensor_pose())));
        REQUIRE(captured);
        CHECK(captured->reply.status == wh::request_status::ok);
        REQUIRE(captured->sample);
        CHECK(captured->sample->point_count == 2);
        CHECK(captured->sample->header.model == "vlp16");
        CHECK_FALSE(captured->recorded);
        REQUIRE(the_world.captures().size() == 1);
        CHECK(the_world.captures()[0].kind == wh::sensor_kind::lidar);
        CHECK(the_world.captures()[0].model == "vlp16");
        CHECK_FALSE(the_world.captures()[0].recorded_frame);
        CHECK(the_world.capture_fetches() == std::vector<std::string>{ captured->reply.sample_key });

        const auto checked = sync_wait_result(
            request_capture(endpoint, lidar_capture_request("vlp16", sensor_pose(), "range: 50\n", true)));
        REQUIRE(checked);
        REQUIRE(checked->sample);
        REQUIRE(checked->recorded);
        CHECK(checked->recorded->point_count == 1);
        REQUIRE(the_world.captures().size() == 2);
        CHECK(the_world.captures()[1].parameters == "range: 50\n");
        CHECK(the_world.captures()[1].recorded_frame);
        CHECK(the_world.capture_fetches().size() == 3);

        // The helper's chunks: synthetic first, recorded second, in world coordinates around the sensor
        const auto geometry = capture_geometry(*checked);
        REQUIRE(geometry);
        REQUIRE(geometry->chunks().size() == 2);
        const auto* synthetic = geometry->find(0);
        REQUIRE(synthetic != nullptr);
        CHECK(synthetic->topology == avis::scene::components::geometry_topology::points);
        CHECK(synthetic->origin.isApprox(Eigen::Vector3d{ 10.0, 0.0, 2.0 }));
        REQUIRE(synthetic->positions.size() == 2);
        CHECK(synthetic->positions[0].isApprox(Eigen::Vector3f{ 0.0f, 1.0f, 0.0f }, 1e-5f)); // +x turned to +y
        CHECK(synthetic->positions[1].isApprox(Eigen::Vector3f{ -2.0f, 0.0f, 0.0f }, 1e-5f));
        CHECK(synthetic->colors == std::vector(2, synthetic_points_color));
        const auto* recorded = geometry->find(1);
        REQUIRE(recorded != nullptr);
        REQUIRE(recorded->positions.size() == 1);
        CHECK(recorded->colors == std::vector(1, recorded_points_color));
    }

    SECTION("a camera is refused: the reply alone, nothing fetched")
    {
        wh::capture_request request = lidar_capture_request("vlp16", sensor_pose());
        request.kind = wh::sensor_kind::camera;
        request.kind_parameters = wh::default_kind_parameters(wh::sensor_kind::camera);
        const auto captured = sync_wait_result(request_capture(endpoint, request));
        REQUIRE(captured);
        CHECK(captured->reply.status == wh::request_status::refused);
        REQUIRE_FALSE(captured->reply.diagnostics.empty());
        CHECK_FALSE(captured->sample);
        CHECK(the_world.capture_fetches().empty());
        const auto geometry = capture_geometry(*captured);
        REQUIRE(geometry);
        CHECK(geometry->chunks().empty());
    }
}

TEST_CASE("sensor capture: without a World there's nothing to capture from", "[workbench][unit]")
{
    const auto captured = sync_wait_result(request_capture(nullptr, lidar_capture_request("vlp16", sensor_pose())));
    REQUIRE_FALSE(captured);
    CHECK(captured.error().message.contains("no World"));
}
