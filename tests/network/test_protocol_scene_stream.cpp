// Shared types, the scene stream and the diagnostics (docs/tasks/13-network.md §13.10,
// docs/design/02-communication.md §5.11, §5.12, §6)

#include "avis/network/byte_views.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/scene_stream.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using namespace avis::network;
    using namespace avis::network::protocol;

    std::vector<std::byte> bytes_of(const message_buffer& buffer)
    {
        const auto span = buffer.span();
        return { span.begin(), span.end() };
    }

    // Frames message, decodes it as T and frames the result again: the two frames must be identical, so every field
    // survived. Returns the decoded message for further checks.
    template<framed_message T>
    T round_trip(const T& message, const std::uint64_t sequence = 7)
    {
        const auto encoded = encode_message(sequence, message);
        REQUIRE(encoded.has_value());
        const std::vector<std::byte> first = bytes_of(*encoded);

        auto decoded = decode_message<T>(first);
        REQUIRE(decoded.has_value());
        CHECK(decoded->first.sequence == sequence);
        CHECK(decoded->first.message_type == T::type);

        const auto again = encode_message(sequence, decoded->second);
        REQUIRE(again.has_value());
        CHECK(bytes_of(*again) == first);
        return std::move(decoded->second);
    }

    pose sample_pose(const double offset)
    {
        pose result;
        result.position = { 1.5 + offset, -2.25, 1e6 };
        result.orientation = Eigen::Quaternionf{ 0.5f, 0.5f, -0.5f, 0.5f };
        return result;
    }

    vehicle_state sample_vehicle_state()
    {
        vehicle_state state;
        state.simulation_time_ns = 1'020'000'000;
        state.pose = sample_pose(3.0);
        state.linear_velocity = { 12.0, 0.1, 0.0 };
        state.angular_velocity = { 0.0, 0.0, 0.05 };
        state.acceleration = { -0.5, 0.2, 9.81 };
        state.speed = -1.25;
        state.steering_angle = 0.125f;
        state.discontinuity = true;
        return state;
    }

    const entity_id world_vehicle = make_entity_id(entity_source::world, 0, 1);
    const entity_id world_sensor = make_entity_id(entity_source::world, 0, 2);
    const entity_id host_object = make_entity_id(entity_source::host, 3, 10);
} // namespace

TEST_CASE("entity_id packing", "[network][unit]")
{
    const entity_id world = make_entity_id(entity_source::world, 0, 0x1234);
    CHECK(world == 0x1234);
    CHECK(source_of(world) == entity_source::world);
    CHECK(host_index_of(world) == 0);
    CHECK(local_of(world) == 0x1234);

    const entity_id host = make_entity_id(entity_source::host, 5, 0xffff'ffff'ffff);
    CHECK(host == 0x0105'ffff'ffff'ffffull);
    CHECK(source_of(host) == entity_source::host);
    CHECK(host_index_of(host) == 5);
    CHECK(local_of(host) == 0xffff'ffff'ffff);

    // The local id is cut to its 48 bits and can't spill into the host index
    const entity_id truncated = make_entity_id(entity_source::host, 1, 0x0001'0000'0000'0001ull);
    CHECK(host_index_of(truncated) == 1);
    CHECK(local_of(truncated) == 1);

    CHECK(make_entity_id(entity_source::world, 0, 0) == no_entity);
    static_assert(host_index_of(make_entity_id(entity_source::host, 255, 1)) == 255);
}

TEST_CASE("Common types round trip", "[network][unit]")
{
    SECTION("property_value, every tag")
    {
        for (const property_value::value_type& value : {
                 property_value::value_type{ true },
                 property_value::value_type{ std::int64_t{ -42 } },
                 property_value::value_type{ 3.5 },
                 property_value::value_type{ std::string{ "car" } },
                 property_value::value_type{ Eigen::Vector3d{ 1.0, 2.0, 3.0 } },
             })
        {
            const property_value written{ value };
            const auto bytes = to_bytes(written);
            REQUIRE(bytes.has_value());
            CHECK(static_cast<std::uint8_t>((*bytes)[0]) == static_cast<std::uint8_t>(written.type()));
            const auto read = from_bytes<property_value>(*bytes);
            REQUIRE(read.has_value());
            CHECK(read->value == written.value);
        }
    }

    SECTION("An unknown property tag is invalid_value")
    {
        const std::vector<std::byte> bytes{ std::byte{ 5 }, std::byte{ 0 } };
        const auto read = from_bytes<property_value>(bytes);
        REQUIRE_FALSE(read.has_value());
        CHECK(is_error(read.error(), protocol_error_kind::invalid_value));
    }

    SECTION("run_frame, diagnostic, phase timings")
    {
        run_frame frame;
        frame.anchor_cell = 0x0123'4567'89ab'cdefull;
        frame.origin_wgs84 = { 48.1, 11.5, 520.25 };
        frame.datum = { 0, 2020.0 };
        frame.epoch = 2026.9;
        const auto frame_bytes = to_bytes(frame);
        REQUIRE(frame_bytes.has_value());
        CHECK(frame_bytes->size() == 8 + 24 + 1 + 8 + 8);
        const auto read_frame = from_bytes<run_frame>(*frame_bytes);
        REQUIRE(read_frame.has_value());
        CHECK(read_frame->anchor_cell == frame.anchor_cell);
        CHECK(read_frame->origin_wgs84 == frame.origin_wgs84);
        CHECK(read_frame->epoch == frame.epoch);

        const diagnostic finding{ severity::warning, "world.spawns[0].at", "not on drivable ground" };
        const auto read_finding = from_bytes<diagnostic>(*to_bytes(finding));
        REQUIRE(read_finding.has_value());
        CHECK(read_finding->severity == severity::warning);
        CHECK(read_finding->path == finding.path);
        CHECK(read_finding->message == finding.message);

        const phase_timings timings{ { "advance", 1200 }, { "observe", 3400 } };
        const auto read_timings = from_bytes<phase_timings>(*to_bytes(timings));
        REQUIRE(read_timings.has_value());
        REQUIRE(read_timings->size() == 2);
        CHECK((*read_timings)[1].name == "observe");
        CHECK((*read_timings)[1].microseconds == 3400);
    }

    SECTION("vehicle_state: every field, quaternion w first")
    {
        const vehicle_state state = sample_vehicle_state();
        const auto bytes = to_bytes(state);
        REQUIRE(bytes.has_value());
        CHECK(bytes->size() == 8 + (24 + 16) + 3 * 24 + 8 + 4 + 1);
        const auto read = from_bytes<vehicle_state>(*bytes);
        REQUIRE(read.has_value());
        CHECK(read->simulation_time_ns == state.simulation_time_ns);
        CHECK(read->pose.position == state.pose.position);
        CHECK(read->pose.orientation.coeffs() == state.pose.orientation.coeffs());
        CHECK(read->linear_velocity == state.linear_velocity);
        CHECK(read->angular_velocity == state.angular_velocity);
        CHECK(read->acceleration == state.acceleration);
        CHECK(read->speed == state.speed);
        CHECK(read->steering_angle == state.steering_angle);
        CHECK(read->discontinuity);
    }
}

TEST_CASE("Scene stream messages round trip", "[network][unit]")
{
    SECTION("entity_update: creates with every field, and removes")
    {
        entity_update update;
        update.step_index = 12;
        entity_operation vehicle;
        vehicle.entity = world_vehicle;
        vehicle.name = "ego";
        vehicle.category = entity_category::vehicle;
        vehicle.flags = entity_flags::primary | entity_flags::pickable;
        vehicle.layer = "";
        vehicle.display.shape = display_shape::mesh_asset;
        vehicle.display.extent = { 4.5f, 1.8f, 1.5f };
        vehicle.display.color = { 10, 20, 30, 200 };
        vehicle.display.opacity = 0.5f;
        vehicle.display.mesh_hash = 0xfeed'beef;
        vehicle.local_pose = sample_pose(0.0);

        entity_operation camera;
        camera.entity = world_sensor;
        camera.parent = world_vehicle;
        camera.name = "front camera";
        camera.category = entity_category::sensor;
        camera.flags = entity_flags::hidden_by_default;
        camera.layer = "sensors/frusta";
        camera.display.shape = display_shape::frustum;
        camera.display.horizontal_fov = 1.2f;
        camera.display.vertical_fov = 0.7f;
        camera.display.range = 80.0f;
        camera.local_pose = sample_pose(1.0);

        entity_operation removal;
        removal.kind = entity_operation_kind::remove;
        removal.entity = host_object;

        update.operations = { vehicle, camera, removal };
        const entity_update read = round_trip(update);
        REQUIRE(read.operations.size() == 3);
        CHECK(read.step_index == 12);
        CHECK(read.operations[0].flags == (entity_flags::primary | entity_flags::pickable));
        CHECK(read.operations[0].display.mesh_hash == 0xfeed'beef);
        CHECK(read.operations[1].parent == world_vehicle);
        CHECK(read.operations[1].layer == "sensors/frusta");
        CHECK(read.operations[1].display.range == 80.0f);
        CHECK(read.operations[2].kind == entity_operation_kind::remove);
        CHECK(read.operations[2].entity == host_object);

        // A remove carries only its kind and entity
        const auto with_removal = serialized_size(entity_update{ .step_index = 0, .operations = { removal } });
        REQUIRE(with_removal.has_value());
        CHECK(*with_removal == 8 + 4 + 1 + 8);

        // Empty
        CHECK(round_trip(entity_update{}).operations.empty());
    }

    SECTION("transform_update with and without extents")
    {
        transform_update update;
        update.step_index = 3;
        update.transforms = {
            { world_vehicle, sample_pose(0.0), std::nullopt },
            { host_object, sample_pose(2.0), Eigen::Vector3f{ 1.0f, 2.0f, 3.0f } },
        };
        update.discontinuous = { host_object };
        const transform_update read = round_trip(update);
        REQUIRE(read.transforms.size() == 2);
        CHECK_FALSE(read.transforms[0].extent.has_value());
        REQUIRE(read.transforms[1].extent.has_value());
        CHECK(*read.transforms[1].extent == Eigen::Vector3f{ 1.0f, 2.0f, 3.0f });
        CHECK(read.discontinuous == std::vector<entity_id>{ host_object });

        CHECK(round_trip(transform_update{}).transforms.empty());
    }

    SECTION("vehicle_state_update")
    {
        const vehicle_state_update update{ .step_index = 51, .entity = world_vehicle, .state = sample_vehicle_state() };
        const vehicle_state_update read = round_trip(update);
        CHECK(read.entity == world_vehicle);
        CHECK(read.state.speed == -1.25);
        CHECK(vehicle_state_update::type == message_type::vehicle_state);
    }

    SECTION("entity_properties with every value type, units and removals")
    {
        entity_properties properties;
        properties.step_index = 9;
        properties.updates = {
            property_update{
                .entity = world_vehicle,
                .set = {
                    { "control.steering", { 0.1 }, "rad" },
                    { "planner.iterations", { std::int64_t{ 17 } }, "" },
                    { "perception.classification", { std::string{ "car" } }, "" },
                    { "collision.state", { true }, "" },
                    { "planner.goal", { Eigen::Vector3d{ 1.0, 2.0, 0.0 } }, "m" },
                },
                .removed = { "planner.old" },
            },
            property_update{ .entity = host_object, .set = {}, .removed = {} },
        };
        const entity_properties read = round_trip(properties);
        REQUIRE(read.updates.size() == 2);
        REQUIRE(read.updates[0].set.size() == 5);
        CHECK(read.updates[0].set[0].unit == "rad");
        CHECK(read.updates[0].set[1].value.type() == property_type::integer);
        CHECK(read.updates[0].set[4].value.type() == property_type::vector3);
        CHECK(read.updates[0].removed == std::vector<std::string>{ "planner.old" });
        CHECK(read.updates[1].set.empty());
    }

    SECTION("geometry_update with every optional field populated and empty")
    {
        geometry_chunk full;
        full.chunk = 4;
        full.topology = geometry_topology::triangles;
        full.origin = { 100.0, 200.0, 0.5 };
        full.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
        full.indices = std::vector<std::uint32_t>{ 0, 1, 2 };
        full.normals = std::vector<Eigen::Vector3f>(3, Eigen::Vector3f::UnitZ());
        full.colors = std::vector<color>{ { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 128 } };
        full.style = { .color = { 1, 2, 3, 4 },
                       .opacity = 0.75f,
                       .lit = true,
                       .line_width = 2.0f,
                       .point_size = 0.05f,
                       .draw_layer = draw_layer::overlay };
        full.labels = std::vector<geometry_label>{ { { 0.5f, 0.5f, 0.0f }, "goal" } };

        geometry_chunk bare;
        bare.chunk = 5;
        bare.operation = chunk_operation::remove;
        bare.topology = geometry_topology::line_strip;

        const geometry_update update{ .step_index = 2, .entity = host_object, .chunks = { full, bare }, .clear = true };
        const geometry_update read = round_trip(update);
        REQUIRE(read.chunks.size() == 2);
        CHECK(read.clear);
        const geometry_chunk& first = read.chunks[0];
        REQUIRE(first.indices.has_value());
        CHECK(*first.indices == std::vector<std::uint32_t>{ 0, 1, 2 });
        REQUIRE(first.colors.has_value());
        CHECK((*first.colors)[2] == color{ 0, 0, 255, 128 });
        REQUIRE(first.labels.has_value());
        CHECK((*first.labels)[0].text == "goal");
        CHECK(first.style.draw_layer == draw_layer::overlay);
        const geometry_chunk& second = read.chunks[1];
        CHECK(second.operation == chunk_operation::remove);
        CHECK_FALSE(second.indices.has_value());
        CHECK_FALSE(second.normals.has_value());
        CHECK_FALSE(second.colors.has_value());
        CHECK_FALSE(second.labels.has_value());
        CHECK(second.positions.empty());
    }

    SECTION("world_tiles")
    {
        world_tiles tiles;
        tiles.anchors = { { 77, { 10.0, -20.0, 0.25 }, Eigen::Quaterniond{ 0.99999, 0.0, 0.0, 0.00447 } } };
        tiles.tiles = {
            { .tile_id = 1001,
              .anchor_cell = 77,
              .lods = { { 0, 0xaaaa }, { 1, 0xbbbb }, { 2, 0xcccc } },
              .origin = { 5.0, 6.0, 7.0 },
              .bounds_min = { -50.0f, -50.0f, -2.0f },
              .bounds_max = { 50.0f, 50.0f, 15.0f } },
            { .tile_id = 1002, .anchor_cell = 77 },
        };
        tiles.sun = { { 0.3f, 0.4f, 0.866f }, { 1.0f, 0.95f, 0.9f } };
        const world_tiles read = round_trip(tiles);
        REQUIRE(read.tiles.size() == 2);
        CHECK(read.tiles[0].lods.size() == 3);
        CHECK(read.tiles[0].lods[2].hash == 0xcccc);
        CHECK(read.tiles[1].lods.empty());
        CHECK(read.anchors[0].rotation.w() == 0.99999);
        CHECK(read.sun.color == Eigen::Vector3f{ 1.0f, 0.95f, 0.9f });

        CHECK(round_trip(world_tiles{}).tiles.empty());
    }

    SECTION("timeline_event, every kind")
    {
        timeline_event events;
        events.step_index = 100;
        for (auto kind = std::uint8_t{ 0 }; kind <= static_cast<std::uint8_t>(timeline_event_kind::model_event); ++kind)
        {
            events.events.push_back(
                { static_cast<timeline_event_kind>(kind),
                  "ego",
                  world_vehicle,
                  host_object,
                  "kerb",
                  "message " + std::to_string(kind) });
        }
        const timeline_event read = round_trip(events);
        REQUIRE(read.events.size() == 11);
        CHECK(read.events[10].kind == timeline_event_kind::model_event);
        CHECK(read.events[10].message == "message 10");
        CHECK(read.events[0].other == host_object);
    }
}

TEST_CASE("Diagnostics round trip", "[network][unit]")
{
    world_status status;
    status.state = world_state::stepping;
    status.step_index = 77;
    status.phase = world_phase::observe;
    status.phase_elapsed_ms = 12'000;
    status.waiting_for = { { "host-a", host_wait_phase::advance, 600, 1 },
                           { "host-b", host_wait_phase::observe, 0, 0 } };
    status.stream_published = 14;
    status.bytes_published = 5'000'000'000ull;
    const world_status read_status = round_trip(status);
    CHECK(read_status.state == world_state::stepping);
    REQUIRE(read_status.waiting_for.size() == 2);
    CHECK(read_status.waiting_for[0].host_id == "host-a");
    CHECK(read_status.waiting_for[0].debug_mode == 1);
    CHECK(read_status.bytes_published == 5'000'000'000ull);
    CHECK(round_trip(world_status{}).waiting_for.empty());

    const log_record with_step{ 1'700'000'000'000'000'000, log_level::warn, "world.contacts", "kerb", 12 };
    const log_record read_with_step = round_trip(with_step);
    CHECK(read_with_step.has_step());
    CHECK(read_with_step.step_index == 12);
    CHECK(read_with_step.level == log_level::warn);

    const log_record without_step{ 5, log_level::critical, "world", "device removed", no_step };
    CHECK_FALSE(round_trip(without_step).has_step());

    const telemetry counters{ 99, { { "tiles.resident", 120.0 }, { "gpu.memory_mb", 2048.5 } } };
    const telemetry read_counters = round_trip(counters);
    REQUIRE(read_counters.counters.size() == 2);
    CHECK(read_counters.counters[1].value == 2048.5);
    CHECK(round_trip(telemetry{}).counters.empty());
}

TEST_CASE("Undeclared enum values are refused both ways", "[network][unit]")
{
    entity_update update;
    entity_operation operation;
    operation.entity = world_vehicle;
    operation.flags = static_cast<entity_flags>(0b1000);
    update.operations = { operation };
    const auto encoded = encode_message(0, update);
    REQUIRE_FALSE(encoded.has_value());
    CHECK(is_error(encoded.error(), protocol_error_kind::invalid_value));

    // A world_status whose state byte is past ended
    auto bytes = to_bytes(world_status{});
    REQUIRE(bytes.has_value());
    (*bytes)[0] = std::byte{ 8 };
    const auto read = from_bytes<world_status>(*bytes);
    REQUIRE_FALSE(read.has_value());
    CHECK(is_error(read.error(), protocol_error_kind::invalid_value));
}

TEST_CASE("validate checks discontinuities, parents and vehicles", "[network][unit]")
{
    SECTION("transform_update")
    {
        transform_update update;
        update.transforms = { { world_vehicle, {}, std::nullopt } };
        update.discontinuous = { world_vehicle };
        CHECK(validate(update).has_value());

        update.discontinuous.push_back(host_object);
        const auto checked = validate(update);
        REQUIRE_FALSE(checked.has_value());
        CHECK(is_error(checked.error(), protocol_error_kind::invalid_value));
    }

    const auto create = [](const entity_id entity, const entity_id parent, const entity_category category)
    {
        entity_operation operation;
        operation.entity = entity;
        operation.parent = parent;
        operation.category = category;
        return operation;
    };

    SECTION("entity_update: a valid tree")
    {
        entity_update update;
        update.operations = {
            create(world_vehicle, no_entity, entity_category::vehicle),
            create(world_sensor, world_vehicle, entity_category::sensor),
            create(host_object, world_vehicle, entity_category::object), // a host's child of the World's vehicle
        };
        CHECK(validate(update).has_value());

        // A parent from an earlier message is fine: only this message's order is checked
        entity_update later;
        later.operations = { create(
            make_entity_id(entity_source::host, 3, 11), host_object, entity_category::geometry) };
        CHECK(validate(later).has_value());
    }

    SECTION("entity_update: a child before its parent")
    {
        entity_update update;
        update.operations = {
            create(world_sensor, world_vehicle, entity_category::sensor),
            create(world_vehicle, no_entity, entity_category::vehicle),
        };
        const auto checked = validate(update);
        REQUIRE_FALSE(checked.has_value());
        CHECK(is_error(checked.error(), protocol_error_kind::invalid_value));
        CHECK(checked.error().message.find("created later") != std::string::npos);
    }

    SECTION("entity_update: a non-root vehicle")
    {
        entity_update update;
        update.operations = {
            create(make_entity_id(entity_source::world, 0, 50), no_entity, entity_category::group),
            create(world_vehicle, make_entity_id(entity_source::world, 0, 50), entity_category::vehicle),
        };
        const auto checked = validate(update);
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().message.find("root") != std::string::npos);
    }

    SECTION("entity_update: entity 0 and self-parenting")
    {
        entity_update zero;
        zero.operations = { create(no_entity, no_entity, entity_category::group) };
        CHECK_FALSE(validate(zero).has_value());

        entity_update self;
        self.operations = { create(world_sensor, world_sensor, entity_category::sensor) };
        CHECK_FALSE(validate(self).has_value());
    }
}

TEST_CASE("Scene stream order", "[network][unit]")
{
    CHECK(scene_stream_order.size() == 7);
    CHECK(scene_stream_rank(message_type::entity_update) == 0);
    CHECK(scene_stream_rank(message_type::world_tiles) == 1);
    CHECK(scene_stream_rank(message_type::transform_update) == 2);
    CHECK(scene_stream_rank(message_type::vehicle_state) == 3);
    CHECK(scene_stream_rank(message_type::entity_properties) == 4);
    CHECK(scene_stream_rank(message_type::geometry_update) == 5);
    CHECK(scene_stream_rank(message_type::timeline_event) == 6);
    CHECK(scene_stream_rank(message_type::world_status) == -1);

    CHECK(follows_scene_stream_order(message_type::entity_update, message_type::world_tiles));
    CHECK(follows_scene_stream_order(message_type::geometry_update, message_type::geometry_update));
    CHECK_FALSE(follows_scene_stream_order(message_type::timeline_event, message_type::transform_update));
    CHECK_FALSE(follows_scene_stream_order(message_type::step_request, message_type::entity_update));

    // Every scene stream message type is in the table, and is stream class
    for (const message_type type : scene_stream_order)
    {
        CHECK(class_of(type) == message_class::stream);
    }
}

TEST_CASE("A geometry_update of exactly 32 MiB encodes; one byte more is payload_too_large", "[network][unit]")
{
    geometry_update update;
    update.entity = host_object;
    geometry_chunk chunk;
    chunk.topology = geometry_topology::points;
    chunk.labels = std::vector<geometry_label>{ { {}, "" } };
    update.chunks = { chunk };

    const auto overhead = serialized_size(update);
    REQUIRE(overhead.has_value());
    const std::size_t limit = payload_limit(message_class::stream);
    const std::size_t remaining = limit - *overhead;

    update.chunks[0].positions.assign(remaining / sizeof(Eigen::Vector3f), Eigen::Vector3f::Ones());
    (*update.chunks[0].labels)[0].text.assign(remaining % sizeof(Eigen::Vector3f), 'x');
    const auto size = serialized_size(update);
    REQUIRE(size.has_value());
    REQUIRE(*size == limit);

    const auto encoded = encode_message(1, update);
    REQUIRE(encoded.has_value());
    CHECK(encoded->size() == frame_header_size + limit);
    const auto decoded = decode_message<geometry_update>(encoded->span());
    REQUIRE(decoded.has_value());
    CHECK(decoded->second.chunks[0].positions.size() == update.chunks[0].positions.size());

    (*update.chunks[0].labels)[0].text.push_back('x');
    const auto too_large = encode_message(1, update);
    REQUIRE_FALSE(too_large.has_value());
    CHECK(is_error(too_large.error(), protocol_error_kind::payload_too_large));
}
