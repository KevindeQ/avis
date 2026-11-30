// What a model believes and draws, as the host's scene stream (docs/tasks/20-driver-host.md §20.7)

#include "driver_host/belief_publisher.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/scene_stream.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace avis::driver_host;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace protocol = avis::network::protocol;
    using avis::network::keys::host_scene_channel;
    using protocol::chunk_operation;
    using protocol::entity_operation_kind;

    constexpr std::uint8_t host_index = 3;
    constexpr protocol::entity_id vehicle = 7; // the World's
    constexpr std::string_view candidates = "planner/candidates";
    constexpr std::string_view clusters = "perception/clusters";
    constexpr float nan_value = std::numeric_limits<float>::quiet_NaN();

    std::vector<std::byte> bytes_of(const stream_frame& frame)
    {
        const auto span = frame.frame.span();
        return { span.begin(), span.end() };
    }

    // A step's messages, decoded
    struct step_messages
    {
        std::vector<std::uint64_t> sequences;
        std::vector<protocol::message_type> types;
        std::vector<std::vector<std::byte>> bytes;
        std::vector<protocol::entity_operation> operations;
        std::vector<protocol::transform_entry> transforms;
        std::vector<protocol::entity_id> discontinuous;
        std::vector<protocol::property_update> properties;
        std::vector<protocol::geometry_update> geometry;
        std::vector<protocol::timeline_event_entry> events;

        const protocol::entity_operation* created(const std::string_view name) const
        {
            const auto found = std::ranges::find_if(
                operations, [&](const auto& o) { return o.kind == entity_operation_kind::create && o.name == name; });
            return found != operations.end() ? &*found : nullptr;
        }

        std::vector<protocol::entity_id> removed() const
        {
            std::vector<protocol::entity_id> ids;
            for (const auto& operation : operations)
            {
                if (operation.kind == entity_operation_kind::remove)
                {
                    ids.push_back(operation.entity);
                }
            }
            return ids;
        }

        const protocol::property_update* properties_of(const protocol::entity_id entity) const
        {
            const auto found = std::ranges::find(properties, entity, &protocol::property_update::entity);
            return found != properties.end() ? &*found : nullptr;
        }
    };

    template<typename Message>
    Message decoded(const stream_frame& frame, const host_scene_channel channel, const std::uint64_t step)
    {
        CHECK(frame.channel == channel);
        auto message = avis::network::decode_message<Message>(frame.frame.span());
        REQUIRE(message);
        CHECK(message->second.step_index == step);
        return std::move(message->second);
    }

    template<typename T>
    void append(std::vector<T>& to, std::vector<T> from)
    {
        std::ranges::move(from, std::back_inserter(to));
    }

    class publisher_fixture
    {
    protected:
        publisher_fixture()
        {
            publisher.start_run("host-a", host_index, vehicle);
        }

        void enable(const std::vector<std::string>& layers)
        {
            publisher.enable_layers(layers);
        }

        // The step's messages, whose order and sequences are checked
        step_messages finish()
        {
            const auto frames = publisher.finish_step(step, next_sequence);
            if (!frames)
            {
                FAIL(frames.error().message);
            }
            step_messages messages;
            for (const stream_frame& frame : *frames)
            {
                const auto header = avis::network::decode_header(frame.frame.span());
                REQUIRE(header);
                CHECK(header->sequence == next_sequence++);
                if (!messages.types.empty())
                {
                    CHECK(protocol::follows_scene_stream_order(messages.types.back(), header->message_type));
                }
                messages.sequences.push_back(header->sequence);
                messages.types.push_back(header->message_type);
                messages.bytes.push_back(bytes_of(frame));
                switch (header->message_type)
                {
                case protocol::message_type::entity_update:
                    {
                        auto update = decoded<protocol::entity_update>(frame, host_scene_channel::entity, step);
                        CHECK(protocol::validate(update));
                        append(messages.operations, std::move(update.operations));
                        break;
                    }
                case protocol::message_type::transform_update:
                    {
                        auto update = decoded<protocol::transform_update>(frame, host_scene_channel::transform, step);
                        CHECK(protocol::validate(update));
                        append(messages.transforms, std::move(update.transforms));
                        append(messages.discontinuous, std::move(update.discontinuous));
                        break;
                    }
                case protocol::message_type::entity_properties:
                    append(
                        messages.properties,
                        decoded<protocol::entity_properties>(frame, host_scene_channel::properties, step).updates);
                    break;
                case protocol::message_type::geometry_update:
                    messages.geometry.push_back(
                        decoded<protocol::geometry_update>(frame, host_scene_channel::geometry, step));
                    break;
                case protocol::message_type::timeline_event:
                    append(
                        messages.events,
                        decoded<protocol::timeline_event>(frame, host_scene_channel::event, step).events);
                    break;
                default:
                    FAIL("a message that isn't the scene stream's");
                }
            }
            // Entities in id order
            CHECK(std::ranges::is_sorted(messages.operations, {}, &protocol::entity_operation::entity));
            CHECK(std::ranges::is_sorted(messages.transforms, {}, &protocol::transform_entry::entity));
            CHECK(std::ranges::is_sorted(messages.properties, {}, &protocol::property_update::entity));
            CHECK(std::ranges::is_sorted(messages.geometry, {}, &protocol::geometry_update::entity));
            ++step;
            return messages;
        }

        model::entity_id create(
            std::string name,
            const model::entity_id parent = model::no_entity,
            const std::string_view layer = {},
            const model::entity_category category = model::entity_category::object)
        {
            return publisher.create(
                { .name = std::move(name), .category = category, .parent = parent, .layer = std::string{ layer } });
        }

        static model::geometry_chunk triangle(const float x = 0.0f)
        {
            return { .positions = { { x, 0.0f, 0.0f }, { x, 1.0f, 0.0f }, { x, 0.0f, 1.0f } } };
        }

        belief_publisher publisher{ 1024 };
        model::belief_writer& belief = publisher;
        model::debug_draw& debug = publisher;
        model::signal_sink& signals = publisher;
        model::event_sink& events = publisher;
        std::uint64_t step = 0;
        std::uint64_t next_sequence = 0;
    };
} // namespace

TEST_CASE_METHOD(publisher_fixture, "debug primitives become one geometry entity per layer", "[driver_host][unit]")
{
    enable({ std::string{ candidates }, std::string{ clusters } });
    const model::draw_style red{ .color = { 255, 0, 0, 255 }, .size = 3.0f };
    const model::draw_style faint{ .color = { 0, 0, 255, 100 }, .size = 3.0f };
    const std::vector<Eigen::Vector3d> path{ { 1000.0, 0.0, 0.0 }, { 1001.0, 0.0, 0.0 }, { 1002.0, 1.0, 0.0 } };
    debug.line(candidates, { 1000.0, 0.0, 0.0 }, { 1005.0, 0.0, 0.0 }, red);
    debug.polyline(candidates, path, red);
    debug.polyline(candidates, path, faint);
    debug.text(candidates, { 5.0, 0.0, 2.0 }, "best", { .color = { 1, 2, 3, 4 } });
    debug.points(clusters, path);
    debug.box(clusters, { .position = { 10.0, 0.0, 1.0 } }, { 4.0, 2.0, 1.5 });
    debug.arrow(clusters, { 0.0, 0.0, 0.0 }, { 10.0, 0.0, 0.0 }, red);
    const step_messages first = finish();

    REQUIRE(first.operations.size() == 2);
    const auto* candidate_layer = first.created(candidates);
    const auto* cluster_layer = first.created(clusters);
    REQUIRE(candidate_layer != nullptr);
    REQUIRE(cluster_layer != nullptr);
    CHECK(candidate_layer->category == protocol::entity_category::geometry);
    CHECK(candidate_layer->layer == candidates);
    CHECK(candidate_layer->parent == protocol::no_entity);
    CHECK(protocol::source_of(candidate_layer->entity) == protocol::entity_source::host);
    CHECK(protocol::host_index_of(candidate_layer->entity) == host_index);

    REQUIRE(first.geometry.size() == 2);
    for (const auto& update : first.geometry)
    {
        CHECK(update.clear);
    }
    const auto& drawn = first.geometry[0].entity == candidate_layer->entity ? first.geometry[0] : first.geometry[1];
    REQUIRE(drawn.chunks.size() == 3); // two alphas and the text
    CHECK(drawn.chunks[0].style.color.a == 100);
    CHECK(drawn.chunks[0].positions.size() == 4);
    CHECK(drawn.chunks[1].style.color.a == 255);
    CHECK(drawn.chunks[1].topology == protocol::geometry_topology::lines);
    CHECK(drawn.chunks[1].style.line_width == 3.0f);
    CHECK(drawn.chunks[1].origin == Eigen::Vector3d{ 1000.0, 0.0, 0.0 });
    REQUIRE(drawn.chunks[1].positions.size() == 6);
    CHECK(drawn.chunks[1].positions[1] == Eigen::Vector3f{ 5.0f, 0.0f, 0.0f });
    REQUIRE(drawn.chunks[1].colors);
    CHECK(drawn.chunks[1].colors->at(0) == protocol::color{ 255, 0, 0, 255 });
    REQUIRE(drawn.chunks[2].labels);
    REQUIRE(drawn.chunks[2].labels->size() == 1);
    CHECK(drawn.chunks[2].labels->at(0).text == "best");
    CHECK(drawn.chunks[2].style.color == protocol::color{ 1, 2, 3, 4 });

    const auto& other = first.geometry[0].entity == cluster_layer->entity ? first.geometry[0] : first.geometry[1];
    REQUIRE(other.chunks.size() == 3); // the box at its width, the arrow at its, the points
    CHECK(other.chunks[0].positions.size() == 24); // twelve edges
    CHECK(other.chunks[1].positions.size() == 10); // a shaft and four barbs
    CHECK(other.chunks[2].topology == protocol::geometry_topology::points);
    CHECK(other.chunks[2].style.point_size == 0.1f);

    // Valid for one step: the next one clears both, and then there's nothing to say
    const step_messages second = finish();
    CHECK(second.operations.empty());
    REQUIRE(second.geometry.size() == 2);
    CHECK(second.geometry[0].clear);
    CHECK(second.geometry[0].chunks.empty());
    CHECK(finish().types.empty());

    // The same entity again
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    const step_messages again = finish();
    CHECK(again.operations.empty());
    REQUIRE(again.geometry.size() == 1);
    CHECK(again.geometry[0].entity == candidate_layer->entity);
}

TEST_CASE_METHOD(publisher_fixture, "a disabled layer publishes nothing", "[driver_host][unit]")
{
    CHECK_FALSE(debug.enabled(candidates));
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    debug.points(clusters, std::vector<Eigen::Vector3d>{ { 0.0, 0.0, nan_value } }); // not looked at
    create("cluster 1", model::no_entity, clusters);
    create("layered group", model::no_entity, "perception/groups");
    CHECK(finish().types.empty());
    CHECK(
        publisher.known_layers() ==
        std::vector<std::string>{ std::string{ clusters }, "perception/groups", std::string{ candidates } });

    // On, off and on again: an entity is removed, and a new one created
    enable({ std::string{ candidates } });
    CHECK(debug.enabled(candidates));
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    const step_messages on = finish();
    REQUIRE(on.created(candidates) != nullptr);
    const protocol::entity_id first = on.created(candidates)->entity;
    CHECK(on.operations.size() == 1);

    enable({});
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    const step_messages off = finish();
    CHECK(off.types == std::vector{ protocol::message_type::entity_update });
    CHECK(off.removed() == std::vector{ first });
    CHECK(finish().types.empty());

    enable({ std::string{ candidates } });
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    const step_messages again = finish();
    REQUIRE(again.created(candidates) != nullptr);
    CHECK(again.created(candidates)->entity > first);

    // What was drawn before its layer was turned off, as at the load, isn't published either
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    enable({});
    CHECK(finish().geometry.empty());

    // A run's layers are its own
    publisher.start_run("host-a", host_index, vehicle);
    CHECK(publisher.known_layers().empty());
}

TEST_CASE_METHOD(publisher_fixture, "entities in a layer come and go with it", "[driver_host][unit]")
{
    enable({ std::string{ clusters } });
    const model::entity_id group = create("group", model::no_entity, clusters, model::entity_category::group);
    const model::entity_id child = create("child", group, {}, model::entity_category::geometry);
    belief.set_property(child, "perception.classification", std::string{ "car" });
    belief.set_geometry(child, 4, triangle());
    const step_messages on = finish();
    REQUIRE(on.operations.size() == 2);
    const protocol::entity_id first_group = on.created("group")->entity;
    CHECK(on.created("child")->parent == first_group);
    CHECK(on.geometry.size() == 1);

    // The subtree goes with one removal. What changes meanwhile isn't published.
    enable({});
    const step_messages off = finish();
    CHECK(off.removed() == std::vector{ first_group });
    belief.set_pose(child, { .position = { 1.0, 2.0, 3.0 } });
    belief.set_property(child, "perception.classification", std::string{ "van" });
    belief.set_geometry(child, 5, triangle(2.0f));
    CHECK(finish().types.empty());
    const model::entity_id late = create("late", child);

    // As it is by then, under new ids; a model's ids stay
    enable({ std::string{ clusters } });
    const step_messages again = finish();
    REQUIRE(again.operations.size() == 3);
    const auto* new_child = again.created("child");
    REQUIRE(new_child != nullptr);
    CHECK(again.created("group")->entity > on.created("child")->entity);
    CHECK(new_child->parent == again.created("group")->entity);
    CHECK(new_child->local_pose.position == Eigen::Vector3d{ 1.0, 2.0, 3.0 });
    CHECK(again.created("late")->parent == new_child->entity);
    CHECK(again.transforms.empty());
    REQUIRE(again.properties_of(new_child->entity) != nullptr);
    CHECK(std::get<std::string>(again.properties_of(new_child->entity)->set.at(0).value.value) == "van");
    REQUIRE(again.geometry.size() == 1);
    REQUIRE(again.geometry[0].chunks.size() == 2);
    CHECK(again.geometry[0].chunks[0].chunk == 4);
    CHECK(again.geometry[0].chunks[0].positions.size() == 3);
    belief.remove(late);
    CHECK(finish().removed() == std::vector{ again.created("late")->entity });
}

TEST_CASE_METHOD(publisher_fixture, "entities are created, moved and removed", "[driver_host][unit]")
{
    CHECK(belief.vehicle() == vehicle);
    const model::entity_id trajectory = create("trajectory", belief.vehicle(), {}, model::entity_category::geometry);
    const model::entity_id car = belief.create(
        { .name = "car",
          .display = { .shape = model::display_shape::box, .extent = { 4.0f, 2.0f, 1.5f }, .color = { 9, 8, 7, 6 } },
          .pickable = false,
          .hidden_by_default = true });
    create("wheel", car);
    belief.set_pose(car, { .position = { 5.0, 0.0, 0.0 } }, true);
    create("point", trajectory);
    belief.remove(create("also gone"));
    const step_messages first = finish();
    REQUIRE(first.operations.size() == 4);
    const auto* created = first.created("car");
    REQUIRE(created != nullptr);
    CHECK(first.created("trajectory")->parent == vehicle);
    CHECK(created->display.shape == protocol::display_shape::box);
    CHECK(created->display.extent == Eigen::Vector3f{ 4.0f, 2.0f, 1.5f });
    CHECK(created->display.color == protocol::color{ 9, 8, 7, 6 });
    CHECK(created->flags == protocol::entity_flags::hidden_by_default);
    CHECK(created->local_pose.position.x() == 5.0); // it's in the operation already
    CHECK(first.transforms.empty());

    belief.set_pose(car, { .position = { 6.0, 0.0, 0.0 } });
    belief.set_extent(car, { 5.0f, 2.0f, 1.5f });
    belief.set_pose(trajectory, {}); // where it is
    const step_messages second = finish();
    CHECK(second.types == std::vector{ protocol::message_type::transform_update });
    REQUIRE(second.transforms.size() == 1);
    CHECK(second.transforms[0].entity == created->entity);
    CHECK(second.transforms[0].local_pose.position.x() == 6.0);
    REQUIRE(second.transforms[0].extent);
    CHECK(second.transforms[0].extent->x() == 5.0f);
    CHECK(second.discontinuous.empty());

    belief.set_pose(car, { .position = { 60.0, 0.0, 0.0 } }, true);
    const step_messages third = finish();
    CHECK(third.discontinuous == std::vector{ created->entity });
    CHECK_FALSE(third.transforms.at(0).extent);

    // The child first, then its parent: only the parent's removal is published, and it's moved no more
    const model::entity_id inner = create("inner", car);
    const step_messages fourth = finish();
    REQUIRE(fourth.created("inner") != nullptr);
    belief.set_pose(inner, { .position = { 1.0, 0.0, 0.0 } });
    belief.remove(inner);
    belief.remove(car);
    const step_messages fifth = finish();
    CHECK(fifth.types == std::vector{ protocol::message_type::entity_update });
    CHECK(fifth.removed() == std::vector{ created->entity });
}

TEST_CASE_METHOD(publisher_fixture, "signals and properties", "[driver_host][unit]")
{
    const model::entity_id car = create("car");
    belief.set_property(car, "perception.track", std::int64_t{ 12 });
    belief.set_property(car, "perception.classification", std::string{ "car" });
    belief.set_property(car, "perception.size", Eigen::Vector3d{ 4.0, 2.0, 1.5 }, "m");
    signals.signal("control.steering", 0.1, "rad");
    signals.signal("control.steering", 0.2, "rad"); // the step's last counts
    signals.signal("planner.cost", 3.0);
    const step_messages first = finish();
    REQUIRE(first.properties.size() == 2);
    const auto& on_vehicle = first.properties[0];
    CHECK(on_vehicle.entity == vehicle);
    REQUIRE(on_vehicle.set.size() == 2);
    CHECK(on_vehicle.set[0].key == "control.steering");
    CHECK(std::get<double>(on_vehicle.set[0].value.value) == 0.2);
    CHECK(on_vehicle.set[0].unit == "rad");
    CHECK(on_vehicle.set[1].key == "planner.cost");
    const protocol::entity_id wire = first.created("car")->entity;
    REQUIRE(first.properties_of(wire) != nullptr);
    CHECK(first.properties_of(wire)->set.size() == 3);

    // A signal is a value of its step, changed or not; the others are published when they change
    signals.signal("control.steering", 0.2, "rad");
    belief.set_property(car, "perception.track", std::int64_t{ 12 });
    belief.set_property(car, "perception.classification", std::string{ "car" });
    const step_messages second = finish();
    REQUIRE(second.properties.size() == 2);
    CHECK(second.properties[0].set.size() == 1);
    REQUIRE(second.properties[1].set.size() == 1);
    CHECK(second.properties[1].set[0].key == "perception.track");
    CHECK(finish().types.empty());

    belief.remove_property(car, "perception.size");
    belief.remove_property(car, "unknown");
    belief.set_property(car, "brief", true);
    belief.remove_property(car, "brief"); // the Workbench never knew it
    belief.remove_property(car, "perception.classification");
    belief.set_property(car, "perception.classification", std::string{ "van" });
    const step_messages third = finish();
    REQUIRE(third.properties.size() == 1);
    CHECK(third.properties[0].removed == std::vector<std::string>{ "perception.size" });
    REQUIRE(third.properties[0].set.size() == 1);
    CHECK(std::get<std::string>(third.properties[0].set[0].value.value) == "van");
}

TEST_CASE_METHOD(publisher_fixture, "geometry changes by chunks", "[driver_host][unit]")
{
    const model::entity_id lanes = create("lanes", model::no_entity, {}, model::entity_category::route);
    for (std::uint32_t chunk = 0; chunk < 3; ++chunk)
    {
        belief.set_geometry(lanes, chunk, triangle(static_cast<float>(chunk)));
    }
    model::geometry_chunk styled = triangle();
    styled.topology = model::geometry_topology::lines;
    styled.origin = { 100.0, 0.0, 0.0 };
    styled.indices = { 0, 1, 1, 2 };
    styled.colors = { { 1, 2, 3, 4 }, {}, {} };
    styled.normals.assign(3, Eigen::Vector3f::UnitZ());
    styled.style = {
        .color = { 5, 6, 7, 8 }, .lit = true, .line_width = 4.0f, .draw_layer = model::draw_layer::overlay
    };
    styled.labels = { { { 0.0f, 0.0f, 1.0f }, "lane 1" } };
    belief.set_geometry(lanes, 9, styled);
    const step_messages first = finish();
    REQUIRE(first.geometry.size() == 1);
    CHECK_FALSE(first.geometry[0].clear);
    REQUIRE(first.geometry[0].chunks.size() == 4);
    const protocol::geometry_chunk& chunk = first.geometry[0].chunks[3];
    CHECK(chunk.chunk == 9);
    CHECK(chunk.topology == protocol::geometry_topology::lines);
    CHECK(chunk.origin.x() == 100.0);
    CHECK(chunk.indices == std::vector<std::uint32_t>{ 0, 1, 1, 2 });
    CHECK(chunk.colors->at(0) == protocol::color{ 1, 2, 3, 4 });
    CHECK(chunk.normals->size() == 3);
    CHECK(chunk.style.color == protocol::color{ 5, 6, 7, 8 });
    CHECK(chunk.style.lit);
    CHECK(chunk.style.line_width == 4.0f);
    CHECK(chunk.style.draw_layer == protocol::draw_layer::overlay);
    CHECK(chunk.labels->at(0).text == "lane 1");
    CHECK_FALSE(first.geometry[0].chunks[0].indices);
    CHECK_FALSE(first.geometry[0].chunks[0].labels);

    belief.set_geometry(lanes, 1, triangle(7.0f));
    belief.remove_geometry(lanes, 0);
    belief.remove_geometry(lanes, 77);
    belief.set_geometry(lanes, 5, triangle());
    belief.remove_geometry(lanes, 5);
    const step_messages second = finish();
    REQUIRE(second.geometry.size() == 1);
    REQUIRE(second.geometry[0].chunks.size() == 2);
    CHECK(second.geometry[0].chunks[0].operation == chunk_operation::remove);
    CHECK(second.geometry[0].chunks[0].chunk == 0);
    CHECK(second.geometry[0].chunks[1].chunk == 1);
    CHECK(second.geometry[0].chunks[1].positions[0].x() == 7.0f);

    belief.clear_geometry(lanes);
    belief.set_geometry(lanes, 2, triangle(8.0f));
    const step_messages third = finish();
    REQUIRE(third.geometry.size() == 1);
    CHECK(third.geometry[0].clear);
    REQUIRE(third.geometry[0].chunks.size() == 1);
    CHECK(third.geometry[0].chunks[0].positions[0].x() == 8.0f);
    CHECK(finish().types.empty());
}

TEST_CASE_METHOD(publisher_fixture, "large geometry is several messages", "[driver_host][unit]")
{
    // The fixture's limit is 1024 bytes of chunks
    enable({ std::string{ candidates } });
    const model::entity_id map = create("map", model::no_entity, {}, model::entity_category::geometry);
    belief.set_geometry(map, 0, triangle());
    model::geometry_chunk large;
    large.topology = model::geometry_topology::points;
    large.positions.assign(200, Eigen::Vector3f::Ones());
    belief.set_geometry(map, 1, large);
    belief.set_geometry(map, 2, triangle());
    const std::vector<Eigen::Vector3d> path(201, Eigen::Vector3d::Ones());
    debug.polyline(candidates, path);
    const step_messages messages = finish();

    const protocol::entity_id map_wire = messages.created("map")->entity;
    std::vector<std::size_t> map_chunks;
    std::size_t drawn = 0;
    bool cleared = false;
    for (const auto& update : messages.geometry)
    {
        if (update.entity == map_wire)
        {
            map_chunks.push_back(update.chunks.size());
            continue;
        }
        CHECK(update.clear == !cleared); // the first only
        cleared = true;
        for (const auto& chunk : update.chunks)
        {
            CHECK(chunk.positions.size() % 2 == 0);
            CHECK(chunk.positions.size() * 16 <= 1024);
            CHECK(chunk.chunk * 64 == drawn);
            drawn += chunk.positions.size();
        }
    }
    CHECK(map_chunks == std::vector<std::size_t>{ 1, 1, 1 });
    CHECK(drawn == 400);
}

TEST_CASE_METHOD(publisher_fixture, "events are markers of the host's", "[driver_host][unit]")
{
    events.event("braking", "an object in the corridor");
    events.event("braking", "again");
    const step_messages messages = finish();
    REQUIRE(messages.events.size() == 2);
    CHECK(messages.events[0].kind == protocol::timeline_event_kind::model_event);
    CHECK(messages.events[0].host_id == "host-a");
    CHECK(messages.events[0].name == "braking");
    CHECK(messages.events[0].message == "an object in the corridor");
    CHECK(messages.events[1].message == "again");
    CHECK(finish().types.empty());
}

namespace
{
    // A step with everything in it
    std::vector<std::byte> whole_run()
    {
        belief_publisher publisher;
        publisher.start_run("host-a", host_index, vehicle);
        publisher.enable_layers(std::vector<std::string>{ std::string{ clusters }, std::string{ candidates } });
        model::belief_writer& belief = publisher;
        model::debug_draw& debug = publisher;
        std::vector<std::byte> bytes;
        std::uint64_t sequence = 0;
        std::vector<model::entity_id> objects;
        for (std::uint64_t step = 0; step < 5; ++step)
        {
            objects.push_back(
                belief.create({ .name = "object", .category = model::entity_category::geometry, .layer = "x" }));
            objects.push_back(belief.create({ .name = "object", .category = model::entity_category::geometry }));
            belief.set_pose(objects[0], { .position = { 1.0 * static_cast<double>(step), 0.0, 0.0 } });
            belief.set_geometry(objects.back(), 0, { .topology = model::geometry_topology::points });
            belief.set_property(objects.back(), "age", static_cast<std::int64_t>(step));
            debug.box(clusters, { .position = { 1.0, 2.0, 3.0 } }, { 1.0, 1.0, 1.0 });
            debug.arrow(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 1.0, 1.0 });
            debug.text(candidates, { 0.0, 0.0, 0.0 }, "text", { .color = { 1, 1, 1, 1 } });
            publisher.signal("cost", 0.5 * static_cast<double>(step), "");
            publisher.event("event", "message");
            auto frames = publisher.finish_step(step, sequence);
            REQUIRE(frames);
            sequence += frames->size();
            for (const stream_frame& frame : *frames)
            {
                const auto part = bytes_of(frame);
                bytes.insert(bytes.end(), part.begin(), part.end());
            }
        }
        return bytes;
    }
} // namespace

TEST_CASE("identical inputs give identical bytes", "[driver_host][unit]")
{
    const std::vector<std::byte> bytes = whole_run();
    CHECK_FALSE(bytes.empty());
    CHECK(whole_run() == bytes);
}

TEST_CASE_METHOD(publisher_fixture, "the whole order of a step", "[driver_host][unit]")
{
    const model::entity_id car = create("car");
    finish();
    enable({ std::string{ candidates } });
    events.event("e", "");
    debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
    signals.signal("s", 1.0);
    belief.set_pose(car, { .position = { 1.0, 0.0, 0.0 } });
    create("another");
    CHECK(
        finish().types == std::vector{ protocol::message_type::entity_update,
                                       protocol::message_type::transform_update,
                                       protocol::message_type::entity_properties,
                                       protocol::message_type::geometry_update,
                                       protocol::message_type::timeline_event });

    // A new run starts over, ids included
    publisher.start_run("host-a", host_index, vehicle);
    create("car");
    step = 0;
    next_sequence = 0;
    const step_messages fresh = finish();
    REQUIRE(fresh.operations.size() == 1);
    CHECK(protocol::local_of(fresh.operations[0].entity) == 1);
}

TEST_CASE_METHOD(publisher_fixture, "a model's mistakes fail the step", "[driver_host][unit]")
{
    enable({ std::string{ candidates } });
    const model::entity_id car = create("car");
    const model::entity_id map = create("map", model::no_entity, {}, model::entity_category::geometry);
    finish();

    struct mistake
    {
        std::function<void()> make;
        std::string expected;
    };
    const std::vector<mistake> mistakes{
        { [&] { belief.set_pose(vehicle, {}); }, "set_pose on the vehicle entity" },
        { [&] { belief.remove(vehicle); }, "remove on the vehicle entity" },
        { [&] { belief.set_pose(12345, {}); }, "which doesn't exist" },
        { [&] { create("orphan", 12345); }, "create of 'orphan' under" },
        { [&]
          {
              belief.remove(car);
              belief.set_property(car, "late", true);
          },
          "which doesn't exist" },
        { [&] { belief.set_pose(car, { .position = { nan_value, 0.0, 0.0 } }); }, "the pose of 'car' isn't finite" },
        { [&] { belief.set_pose(car, { .orientation = { 2.0, 0.0, 0.0, 0.0 } }); }, "no unit quaternion" },
        { [&] { belief.set_extent(car, { nan_value, 0.0f, 0.0f }); }, "the extent of 'car'" },
        { [&] { belief.create({ .name = "odd", .display = { .opacity = nan_value } }); }, "the display of 'odd'" },
        { [&] { belief.set_property(car, "size", static_cast<double>(nan_value)); }, "the property 'size' of 'car'" },
        { [&] { belief.set_property(car, "", true); }, "has no key" },
        { [&] { belief.set_geometry(car, 0, triangle()); }, "neither geometry nor a route" },
        { [&] { belief.set_geometry(vehicle, 0, triangle()); }, "set_geometry on the vehicle entity" },
        { [&]
          {
              auto chunk = triangle();
              chunk.indices = { 0, 1, 3 };
              belief.set_geometry(map, 2, chunk);
          },
          "the geometry chunk 2 of 'map' has the index 3, but only 3 positions" },
        { [&]
          {
              auto chunk = triangle();
              chunk.indices = { 0, 1 };
              belief.set_geometry(map, 0, chunk);
          },
          "no whole triangles" },
        { [&]
          {
              auto chunk = triangle();
              chunk.topology = model::geometry_topology::lines;
              belief.set_geometry(map, 0, chunk);
          },
          "no whole lines" },
        { [&]
          {
              auto chunk = triangle();
              chunk.topology = model::geometry_topology::points;
              chunk.indices = { 0 };
              belief.set_geometry(map, 0, chunk);
          },
          "points can't have" },
        { [&]
          {
              auto chunk = triangle();
              chunk.colors.resize(2);
              belief.set_geometry(map, 0, chunk);
          },
          "2 colours for 3 positions" },
        { [&]
          {
              auto chunk = triangle();
              chunk.normals.assign(1, Eigen::Vector3f::UnitZ());
              belief.set_geometry(map, 0, chunk);
          },
          "1 normals for 3 positions" },
        { [&] { belief.set_geometry(map, 0, triangle(nan_value)); }, "numbers that aren't finite" },
        { [&] { debug.line(candidates, { 0.0, 0.0, 0.0 }, { 1e300, 0.0, 0.0 }); }, "'planner/candidates' isn't" },
        { [&] { signals.signal("cost", static_cast<double>(nan_value)); }, "the signal 'cost' isn't finite" },
        { [&] { signals.signal("", 1.0); }, "a signal has no name" },
    };
    for (const mistake& wrong : mistakes)
    {
        INFO(wrong.expected);
        publisher.start_run("host-a", host_index, vehicle);
        enable({ std::string{ candidates } });
        REQUIRE(create("car") == car); // a fresh run gives the same ids
        REQUIRE(create("map", model::no_entity, {}, model::entity_category::geometry) == map);
        wrong.make();
        signals.signal("cost", static_cast<double>(nan_value)); // the first is what's told
        const auto frames = publisher.finish_step(0, 0);
        REQUIRE_FALSE(frames);
        CHECK_THAT(frames.error().message, ContainsSubstring(wrong.expected));
    }

    // A message over the stream class's limit
    publisher.start_run("host-a", host_index, vehicle);
    REQUIRE(create("car") == car);
    REQUIRE(create("map", model::no_entity, {}, model::entity_category::geometry) == map);
    model::geometry_chunk huge;
    huge.topology = model::geometry_topology::points;
    huge.positions.assign(3'000'000, Eigen::Vector3f::Zero());
    belief.set_geometry(map, 0, std::move(huge));
    const auto frames = publisher.finish_step(0, 0);
    REQUIRE_FALSE(frames);
    CHECK_THAT(frames.error().message, ContainsSubstring("the step's geometry can't be published"));
}
