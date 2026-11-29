// Contacts and the drivable area (docs/tasks/19-world.md §19.10, docs/design/05-world.md §7, D-223, D-258) on the
// synthetic test world: a vehicle 1 cm from the wall is in contact and 3 cm isn't; climbing the kerb gives kerb, not
// obstacle; a two-second scrape is one start and one end; driving onto the sidewalk and back gives left_drivable and
// entered_drivable; a vehicle over the hole gives no_ground; touching an actor box gives actor; and a ghost host's
// vehicle in another group gives no contact.
//
// The synthetic world (tools/world-builder/scripts/make_synthetic_world.py), in its level-19 cell's local frame, x
// east and y north, heights above 162 m: the road at |y| ≤ 5, kerbs 0.15 m high at |y| = 5, sidewalks to |y| = 9, the
// wall at y = 9 from 0.15 m to 6 m, terrain south of the sidewalk with a hole at 10 ≤ x ≤ 12, −14 ≤ y ≤ −12.

#include "helpers/runtime_fixture.h"
#include "world/composed_state.h"
#include "world/contact_report.h"
#include "world/contacts.h"
#include "world/scene_publisher.h"
#include "world/world_store.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/runtime.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;

namespace
{
    namespace protocol = network::protocol;
    namespace wh = network::protocol::world_host;

    constexpr double ground_height_m = 162.0;
    constexpr double kerb_height_m = 0.15;
    constexpr std::int64_t dt_ns = 20'000'000;

    constexpr protocol::entity_id vehicle_a = 0x0100'0000'0000'0010;
    constexpr protocol::entity_id vehicle_b = 0x0101'0000'0000'0010;
    constexpr protocol::entity_id actor_entity = 0x0000'0000'0000'0042;

    geo::cell_id synthetic_cell()
    {
        return geo::cell_id::containing(geo::geodetic{ .latitude_deg = 49.0094, .longitude_deg = 8.4044 }, 19);
    }

    Eigen::Vector3d local(const double x, const double y, const double height)
    {
        const geo::cell_id cell = synthetic_cell();
        return geo::geodetic_to_anchor(geo::cell_centre_geodetic(cell), cell.ancestor(geo::anchor_level)) +
               Eigen::Vector3d{ x, y, ground_height_m + height };
    }

    // A car-sized box in the vehicle frame: 4 m from 0.8 m behind the rear axle, 2 m wide, from 5 cm above the ground
    // to 1.45 m
    std::shared_ptr<const geometry::mesh_bvh> car_box()
    {
        return box_mesh({ 4.0F, 2.0F, 1.4F }, { 1.2F, 0.0F, 0.75F });
    }

    contact_vehicle car(const protocol::entity_id entity)
    {
        auto mesh = car_box();
        return { .entity = entity, .contact_mesh = mesh, .footprint = footprint_of(mesh->bounds()) };
    }

    composed_vehicle placed(
        const protocol::entity_id entity,
        const Eigen::Vector3d& position,
        const visibility_group group = { 0 },
        std::string host_id = "host-a")
    {
        composed_vehicle vehicle{ .host_id = std::move(host_id), .entity = entity, .group = group };
        vehicle.state.pose.position = position;
        return vehicle;
    }

    runtime_configuration contacts_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    class contacts_fixture
    {
    protected:
        contacts_fixture()
        {
            auto created = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(created.has_value());
            store_ = std::move(*created);
            auto pack =
                world_asset::world_asset_pack::open(std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic");
            REQUIRE(pack.has_value());
            auto frame = geo::make_run_frame(synthetic_cell());
            REQUIRE(frame.has_value());
            store_->open(std::move(*pack), *frame);
            // The whole synthetic world is active
            store_->set_active_radius(100.0);
            const std::vector<active_centre> centres{ { .position = local(0.0, 0.0, 0.0) } };
            std::promise<result<void>> done;
            store_->ensure_active(centres, [&done](result<void> outcome) { done.set_value(std::move(outcome)); });
            REQUIRE(done.get_future().get().has_value());
        }

        // A checker for vehicles A and B, and the actor box of index 0: 1 m on each side
        contact_checker checker()
        {
            return contact_checker{ *store_,
                                    { car(vehicle_a), car(vehicle_b) },
                                    { { .entity = actor_entity, .box = box_mesh({ 1.0F, 1.0F, 1.0F }) } } };
        }

        composed_state state_with(std::vector<composed_vehicle> vehicles, const std::uint64_t step = 0) const
        {
            return { .step_index = step,
                     .simulation_time_ns = static_cast<std::int64_t>(step) * dt_ns,
                     .actors = {},
                     .vehicles = std::move(vehicles),
                     .active_tiles = store_->active() };
        }

        // The state's vehicles with their checked contacts and drivable area
        static composed_state checked(contact_checker& contacts, composed_state state)
        {
            auto result = contacts.check(state);
            REQUIRE(result.has_value());
            REQUIRE(result->size() == state.vehicles.size());
            for (std::size_t i = 0; i < state.vehicles.size(); ++i)
            {
                state.vehicles[i].contacts = (*result)[i].contacts;
                state.vehicles[i].on_drivable = (*result)[i].on_drivable;
                state.vehicles[i].no_ground = (*result)[i].no_ground;
            }
            return state;
        }

        avis::runtime runtime_{ contacts_runtime_configuration() };
        std::unique_ptr<world_store> store_;
    };

    // The timeline events in a step's scene frames
    std::vector<protocol::timeline_event_entry> events_in(const std::vector<scene_frame>& frames)
    {
        std::vector<protocol::timeline_event_entry> events;
        for (const scene_frame& frame : frames)
        {
            if (frame.channel != network::keys::world_scene_channel::event)
            {
                continue;
            }
            auto decoded = network::decode_message<protocol::timeline_event>(frame.frame.span());
            REQUIRE(decoded.has_value());
            for (auto& entry : decoded->second.events)
            {
                events.push_back(std::move(entry));
            }
        }
        return events;
    }

    std::vector<protocol::timeline_event_kind> kinds(const std::vector<protocol::timeline_event_entry>& events)
    {
        std::vector<protocol::timeline_event_kind> result;
        for (const auto& event : events)
        {
            result.push_back(event.kind);
        }
        return result;
    }
} // namespace

TEST_CASE_METHOD(contacts_fixture, "A vehicle 1 cm from the wall is in contact, 3 cm isn't", "[world][unit]")
{
    contact_checker contacts = checker();
    // On the north sidewalk, its left side 1 cm from the wall at y = 9
    const composed_state close_by = checked(contacts, state_with({ placed(vehicle_a, local(5.0, 7.99, kerb_height_m)) }));
    const auto& touching = close_by.vehicles[0].contacts;
    REQUIRE(touching.size() == 1);
    CHECK(touching[0].other == protocol::no_entity);
    CHECK(touching[0].type == wh::contact_type::obstacle);
    CHECK(touching[0].depth == 0.0f); // apart, within the tolerance
    CHECK_THAT(touching[0].point.y(), Catch::Matchers::WithinAbs(1.005, 1e-3)); // vehicle frame: between the two
    CHECK(touching[0].point.x() >= -0.8f);
    CHECK(touching[0].point.x() <= 3.2f);

    const composed_state away = checked(contacts, state_with({ placed(vehicle_a, local(5.0, 7.97, kerb_height_m)) }));
    CHECK(away.vehicles[0].contacts.empty());

    // Pushed 5 cm into the wall: in contact, about 5 cm deep
    const composed_state into = checked(contacts, state_with({ placed(vehicle_a, local(5.0, 8.05, kerb_height_m)) }));
    REQUIRE(into.vehicles[0].contacts.size() == 1);
    CHECK_THAT(into.vehicles[0].contacts[0].depth, Catch::Matchers::WithinAbs(0.05, 1e-3));
}

TEST_CASE_METHOD(contacts_fixture, "A vehicle climbing the kerb gets kerb, not obstacle", "[world][unit]")
{
    contact_checker contacts = checker();
    // Across the south kerb at y = −5, on the road: the kerb's side runs through its body from 5 cm to 15 cm
    const composed_state state = checked(contacts, state_with({ placed(vehicle_a, local(5.0, -5.0, 0.0)) }));
    const auto& found = state.vehicles[0].contacts;
    REQUIRE(found.size() == 1);
    CHECK(found[0].other == protocol::no_entity);
    CHECK(found[0].type == wh::contact_type::kerb);
    CHECK_THAT(found[0].depth, Catch::Matchers::WithinAbs(0.10, 1e-3)); // the kerb's top above the sill
    CHECK_FALSE(state.vehicles[0].on_drivable); // half of it is over the sidewalk
}

TEST_CASE_METHOD(contacts_fixture, "A two-second scrape is one start and one end", "[world][unit]")
{
    contact_checker contacts = checker();
    scene_publisher publisher;
    std::vector<std::pair<std::uint64_t, protocol::timeline_event_entry>> events;
    std::vector<std::uint64_t> property_steps;
    // 3 s at 20 ms: 1 cm from the wall from 0.5 s to 2.5 s, 50 cm from it otherwise
    for (std::uint64_t k = 0; k < 150; ++k)
    {
        const double y = k >= 25 && k < 125 ? 7.99 : 7.5;
        auto state = std::make_shared<const composed_state>(checked(
            contacts,
            state_with({ placed(vehicle_a, local(-5.0 + 0.2 * static_cast<double>(k) / 10.0, y, kerb_height_m)) }, k)));
        auto frames = publisher.step_messages(state);
        REQUIRE(frames.has_value());
        for (auto& event : events_in(*frames))
        {
            events.emplace_back(k, std::move(event));
        }
        for (const scene_frame& frame : *frames)
        {
            if (frame.channel == network::keys::world_scene_channel::properties)
            {
                property_steps.push_back(k);
            }
        }
    }
    // On the sidewalk all along: left_drivable at step 0, then the scrape's start and end
    REQUIRE(events.size() == 3);
    CHECK(events[0].first == 0);
    CHECK(events[0].second.kind == protocol::timeline_event_kind::left_drivable);
    CHECK(events[1].first == 25);
    CHECK(events[1].second.kind == protocol::timeline_event_kind::contact_start);
    CHECK(events[1].second.entity == vehicle_a);
    CHECK(events[1].second.other == protocol::no_entity);
    CHECK(events[1].second.name == "obstacle");
    CHECK(events[1].second.host_id == "host-a");
    CHECK(events[2].first == 125);
    CHECK(events[2].second.kind == protocol::timeline_event_kind::contact_end);
    // collision.* in the first state, and when the scrape starts and ends
    CHECK(property_steps == std::vector<std::uint64_t>{ 0, 25, 125 });
}

TEST_CASE_METHOD(
    contacts_fixture, "Driving onto the sidewalk and back leaves and re-enters the drivable area", "[world][unit]")
{
    contact_checker contacts = checker();
    const composed_state road = checked(contacts, state_with({ placed(vehicle_a, local(5.0, -2.0, 0.0)) }, 0));
    const composed_state sidewalk =
        checked(contacts, state_with({ placed(vehicle_a, local(5.0, -7.0, kerb_height_m)) }, 1));
    const composed_state back = checked(contacts, state_with({ placed(vehicle_a, local(5.0, -2.0, 0.0)) }, 2));
    CHECK(road.vehicles[0].on_drivable);
    CHECK(road.vehicles[0].contacts.empty());
    CHECK_FALSE(sidewalk.vehicles[0].on_drivable);
    CHECK_FALSE(sidewalk.vehicles[0].no_ground);
    CHECK(sidewalk.vehicles[0].contacts.empty()); // ground isn't an obstacle
    CHECK(back.vehicles[0].on_drivable);

    CHECK(contact_events(nullptr, road.vehicles[0]).empty());
    CHECK(
        kinds(contact_events(&road.vehicles[0], sidewalk.vehicles[0])) ==
        std::vector{ protocol::timeline_event_kind::left_drivable });
    CHECK(contact_events(&sidewalk.vehicles[0], sidewalk.vehicles[0]).empty());
    CHECK(
        kinds(contact_events(&sidewalk.vehicles[0], back.vehicles[0])) ==
        std::vector{ protocol::timeline_event_kind::entered_drivable });
}

TEST_CASE_METHOD(contacts_fixture, "A vehicle over the hole gives no_ground", "[world][unit]")
{
    contact_checker contacts = checker();
    // On the terrain, its front right corner over the hole's middle (11, −13)
    const composed_state over = checked(contacts, state_with({ placed(vehicle_a, local(7.8, -12.0, kerb_height_m)) }));
    CHECK(over.vehicles[0].no_ground);
    CHECK_FALSE(over.vehicles[0].on_drivable);
    CHECK(
        kinds(contact_events(nullptr, over.vehicles[0])) ==
        std::vector{ protocol::timeline_event_kind::left_drivable, protocol::timeline_event_kind::no_ground });
    CHECK(contact_events(&over.vehicles[0], over.vehicles[0]).empty()); // once, not every step

    // Beside it, ground under every corner
    const composed_state beside =
        checked(contacts, state_with({ placed(vehicle_a, local(3.0, -12.0, kerb_height_m)) }));
    CHECK_FALSE(beside.vehicles[0].no_ground);
}

TEST_CASE_METHOD(contacts_fixture, "A vehicle touching an actor box gets actor", "[world][unit]")
{
    contact_checker contacts = checker();
    // On the road; a 1 m box 1 cm ahead of its front at x = 8.2
    composed_state state = state_with({ placed(vehicle_a, local(5.0, -2.0, 0.0)) });
    state.actors.push_back({ .actor = 0, .entity = actor_entity, .pose = { .translation = local(8.71, -2.0, 0.5) } });
    state = checked(contacts, std::move(state));
    const auto& found = state.vehicles[0].contacts;
    REQUIRE(found.size() == 1);
    CHECK(found[0].other == actor_entity);
    CHECK(found[0].type == wh::contact_type::actor);

    const protocol::property_update properties = *collision_properties(nullptr, state.vehicles[0]);
    CHECK(properties.entity == vehicle_a);
    REQUIRE(properties.set.size() == 3);
    CHECK(properties.set[0].key == "collision.state");
    CHECK(std::get<std::string>(properties.set[0].value.value) == "contact");
    CHECK(properties.set[1].key == "collision.other");
    CHECK(std::get<std::int64_t>(properties.set[1].value.value) == static_cast<std::int64_t>(actor_entity));
    CHECK(properties.set[2].key == "collision.type");
    CHECK(std::get<std::string>(properties.set[2].value.value) == "actor");

    // 3 cm ahead, no contact
    composed_state apart = state_with({ placed(vehicle_a, local(5.0, -2.0, 0.0)) });
    apart.actors.push_back({ .actor = 0, .entity = actor_entity, .pose = { .translation = local(8.73, -2.0, 0.5) } });
    CHECK(checked(contacts, std::move(apart)).vehicles[0].contacts.empty());
}

TEST_CASE_METHOD(contacts_fixture, "A ghost host's vehicle in another group gives no contact", "[world][unit]")
{
    contact_checker contacts = checker();
    // B overlaps A by a metre from behind, on the road
    const auto pair = [&](const visibility_group b_group)
    {
        return checked(
            contacts,
            state_with(
                { placed(vehicle_a, local(5.0, -2.0, 0.0), { 0 }, "host-a"),
                  placed(vehicle_b, local(2.0, -2.0, 0.0), b_group, "host-b") }));
    };

    const composed_state ghosts = pair({ 1 });
    CHECK(ghosts.vehicles[0].contacts.empty());
    CHECK(ghosts.vehicles[1].contacts.empty());

    const composed_state shared = pair({ 0 });
    REQUIRE(shared.vehicles[0].contacts.size() == 1);
    CHECK(shared.vehicles[0].contacts[0].other == vehicle_b);
    CHECK(shared.vehicles[0].contacts[0].type == wh::contact_type::vehicle);
    REQUIRE(shared.vehicles[1].contacts.size() == 1);
    CHECK(shared.vehicles[1].contacts[0].other == vehicle_a);
    CHECK(shared.vehicles[1].contacts[0].type == wh::contact_type::vehicle);
    CHECK(shared.vehicles[0].contacts[0].depth > 0.9f); // B's front corners 1 m inside A's box
}
