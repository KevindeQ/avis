// The Workbench ↔ host catalogue (docs/tasks/13-network.md §13.11, docs/design/02-communication.md §5.3, §5.4, §5.8,
// §5.9)

#include "helpers/protocol_round_trip.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using namespace avis::network;
    using namespace avis::network::protocol;
    using avis::tests::round_trip;

    world_host::camera_calibration fisheye()
    {
        return { .model = world_host::camera_model::mei,
                 .width = 1400,
                 .height = 1400,
                 .fx = 1336.2,
                 .fy = 1335.8,
                 .cx = 716.9,
                 .cy = 705.8,
                 .xi = 2.2134,
                 .k1 = 0.0166,
                 .k2 = 1.3966,
                 .k3 = 0.0,
                 .p1 = 0.0004,
                 .p2 = -0.0003 };
    }
} // namespace

TEST_CASE("Host discovery messages round trip", "[network][unit]")
{
    SECTION("describe_request and describe_reply")
    {
        CHECK(round_trip(host::describe_request{ .protocol_major = 1, .protocol_minor = 0 }).protocol_major == 1);

        host::describe_reply reply;
        reply.host_id = "lab-pc-3";
        reply.host_version = "0.2.0";
        reply.host_name = "lab-pc-3.local";
        reply.build_id = "a1b2c3d4";
        reply.protocol_major = 1;
        reply.world_host_api_major = 1;
        reply.world_host_api_minor = 2;
        reply.binding = { binding_state::unbound, "" };
        reply.models = {
            { "lane_follower", "1.0.0", "Follows the route's lane", "type: object\nproperties: {}\n" },
            { "recorded_trajectory", "1.0.0", "Replays the recorded drive", "" },
        };
        reply.debug_mode = { false, 0 };
        const host::describe_reply read = round_trip(reply);
        CHECK(read.build_id == "a1b2c3d4");
        CHECK(read.world_host_api_minor == 2);
        REQUIRE(read.models.size() == 2);
        CHECK(read.models[0].parameters_schema == "type: object\nproperties: {}\n");

        CHECK(round_trip(host::describe_reply{}).models.empty());
    }

    SECTION("connect carries the scenario's id; disconnect")
    {
        const auto request = round_trip(
            host::connect_request{ .protocol_major = 1,
                                   .protocol_minor = 0,
                                   .workbench_version = "0.2.0",
                                   .session_id = "0123456789abcdef",
                                   .as_host_id = "ego" });
        CHECK(request.as_host_id == "ego");
        CHECK(host::connect_request::type == message_type::host_connect_request);

        CHECK(round_trip(host::connect_reply{ connect_status::ok, "ego" }).id == "ego");
        round_trip(host::disconnect_request{});
        CHECK(round_trip(host::disconnect_reply{}).status == reply_status::ok);
    }
}

TEST_CASE("Host control messages round trip", "[network][unit]")
{
    SECTION("load_request, populated and empty")
    {
        host::load_request request;
        request.host_setup = "avis_host_setup: 1\nname: lane follower\n";
        request.contact_mesh = std::vector<std::uint8_t>(1000, 0x42);
        request.display_model = std::vector<std::uint8_t>(10, 0x07);
        request.world_id = "local-world";
        request.host_index = 2;
        request.random_seed = 0x1234'5678'9abc'def0ull;
        request.timestep_ns = 20'000'000;
        request.step_count = 3001;
        request.run_frame = { 0x1234, { 48.98, 8.39, 112.0 }, { 0, 2020.0 }, 2013.4 };
        request.vehicle_entity = make_entity_id(entity_source::world, 0, 1);
        request.initial_state.pose.position = { 1.0, 2.0, 0.0 };
        request.route = "recorded_drive";
        request.enabled_layers = { "planner/candidates", "perception/boxes" };
        const host::load_request read = round_trip(request);
        CHECK(read.contact_mesh.size() == 1000);
        REQUIRE(read.display_model.has_value());
        CHECK(read.display_model->size() == 10);
        CHECK(read.host_index == 2);
        CHECK(read.route == std::optional<std::string>{ "recorded_drive" });
        CHECK(read.enabled_layers.size() == 2);

        const host::load_request empty = round_trip(host::load_request{});
        CHECK(empty.contact_mesh.empty());
        CHECK_FALSE(empty.display_model.has_value());
        CHECK_FALSE(empty.route.has_value());
    }

    SECTION("load_reply, every status, with and without a calibration")
    {
        host::load_reply reply;
        reply.message = "ok";
        reply.diagnostics = { { severity::warning, "host.sensors[0].rate_hz", "clamped to 50 Hz" } };
        reply.effective_parameters = "target_speed: 8.0\n";
        reply.sensors = {
            { "fisheye_left",
              1,
              "avis/s/world/w/sensor/ego/1",
              world_host::sensor_kind::camera,
              "rasterized_camera",
              "width: 1400\n",
              fisheye() },
            { "roof_lidar",
              2,
              "avis/s/world/w/sensor/ego/2",
              world_host::sensor_kind::lidar,
              "raycast_mesh",
              "",
              std::nullopt },
        };
        reply.privileged = { "ideal_objects" };
        for (auto status = std::uint8_t{ 0 }; status <= static_cast<std::uint8_t>(host::load_status::load_failed);
             ++status)
        {
            reply.status = static_cast<host::load_status>(status);
            const host::load_reply read = round_trip(reply);
            CHECK(read.status == reply.status);
            REQUIRE(read.sensors.size() == 2);
            REQUIRE(read.sensors[0].calibration.has_value());
            CHECK(read.sensors[0].calibration->model == world_host::camera_model::mei);
            CHECK(read.sensors[0].calibration->xi == 2.2134);
            CHECK_FALSE(read.sensors[1].calibration.has_value());
            CHECK(read.sensors[1].kind == world_host::sensor_kind::lidar);
            CHECK(read.privileged == std::vector<std::string>{ "ideal_objects" });
        }
        CHECK(round_trip(host::load_reply{}).sensors.empty());
    }

    SECTION("unload and layers")
    {
        round_trip(host::unload_request{});
        CHECK(round_trip(host::unload_reply{ reply_status::failed, "no run" }).message == "no run");

        CHECK(round_trip(host::layers_request{ { "planner/candidates" } }).enabled_layers.size() == 1);
        CHECK(round_trip(host::layers_request{}).enabled_layers.empty());
        const auto layers = round_trip(host::layers_reply{ reply_status::ok, { "planner/candidates", "debug/text" } });
        CHECK(layers.known_layers.size() == 2);
        CHECK(round_trip(host::layers_reply{}).known_layers.empty());
    }
}

TEST_CASE("A host_load_request with a 31 MiB contact mesh fits; 33 MiB doesn't", "[network][unit]")
{
    CHECK(class_of(host::load_request::type) == message_class::bulk_request);
    CHECK(class_of(host::load_reply::type) == message_class::request_reply);

    host::load_request request;
    request.host_setup = "avis_host_setup: 1\n";
    request.world_id = "local-world";

    request.contact_mesh.assign(std::size_t{ 31 } << 20, 0x5a);
    const auto fits = encode_message(0, request);
    REQUIRE(fits.has_value());
    const auto decoded = decode_message<host::load_request>(fits->span());
    REQUIRE(decoded.has_value());
    CHECK(decoded->second.contact_mesh.size() == std::size_t{ 31 } << 20);

    request.contact_mesh.assign(std::size_t{ 33 } << 20, 0x5a);
    const auto too_large = encode_message(0, request);
    REQUIRE_FALSE(too_large.has_value());
    CHECK(is_error(too_large.error(), protocol_error_kind::payload_too_large));
}
