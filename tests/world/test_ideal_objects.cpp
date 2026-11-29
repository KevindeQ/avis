// ideal_objects (docs/tasks/19-world.md §19.14, docs/design/02a-world-host-protocol.md §6.3): on the synthetic world,
// the wall hides an actor behind it, the range is limited to R, the groups and filters hold and the noise is seeded; in
// a run, requests see state k−1 in phase 1 and k in phase 2, and every answer and its marker are in the step's stream.

#include "helpers/runtime_fixture.h"
#include "world/requests/ideal_objects.h"
#include "world/requests_fixture.h"
#include "world/sensor_bench.h"
#include "world/step_bvh.h"
#include "world/world_store.h"

#include "avis/world_asset/class_table.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using avis::tests::requests_fixture;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;

    world_asset::class_id class_of(const std::string_view name)
    {
        return world_asset::avis_class_table().find(name)->id;
    }

    // The synthetic world active around a bench with three hosts (a and b in one group, c in another), host-a on the
    // road, and three added actors: a car 15 m ahead, a person beside it, and a truck behind the wall (y = 9), in the
    // building
    class objects_fixture
    {
    protected:
        objects_fixture() : runtime_{ configuration() }
        {
            (void)bench_.add_host({ 0 });
            (void)bench_.add_host({ 1 });
            loaded_run& run = bench_.run();
            for (std::size_t i = 0; i < 3; ++i)
            {
                run.hosts.push_back(*bench_.wired().hosts[i].host);
                registered_vehicle& vehicle = bench_.vehicle(i);
                vehicle.contact_bvh = box_mesh({ 4.0F, 2.0F, 1.4F }, { 1.2F, 0.0F, 0.75F });
                vehicle.contact_mesh.bounds = vehicle.contact_bvh->bounds();
            }
            const auto at = [&](const double x, const double y, const double z, const double yaw)
            {
                return geo::rigid_transform{ .translation = bench_.road() + Eigen::Vector3d{ x, y, z },
                                             .rotation = Eigen::Quaterniond{
                                                 Eigen::AngleAxisd{ yaw, Eigen::Vector3d::UnitZ() } } };
            };
            const std::vector<placed_actor> added{
                { .actor_class = class_of("car"), .extent = { 4.0F, 1.8F, 1.5F }, .pose = at(15.0, 0.0, 0.8, 0.5) },
                { .actor_class = class_of("person"), .extent = { 0.5F, 0.5F, 1.8F }, .pose = at(15.0, 4.0, 0.95, 0) },
                { .actor_class = class_of("truck"), .extent = { 5.0F, 2.5F, 3.0F }, .pose = at(0.0, 13.0, 1.8, 0) },
            };
            run.actors = actor_track_player{
                nullptr, added, bench_.frame(), { .first_entity_local = first_world_entity_local }
            };

            auto store = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
            auto pack =
                world_asset::world_asset_pack::open(std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic");
            REQUIRE(pack.has_value());
            store_->open(std::move(*pack), bench_.frame());
            store_->set_active_radius(100.0);
            const std::vector<active_centre> centres{ { .position = bench_.road() } };
            std::promise<result<void>> done;
            store_->ensure_active(centres, [&done](result<void> outcome) { done.set_value(std::move(outcome)); });
            REQUIRE(done.get_future().get().has_value());
            bench_.active_tiles = store_->active();

            view_.run = std::shared_ptr<const loaded_run>{ std::shared_ptr<void>{}, &run };
            view_.active_radius_m = 100.0;
            for (std::size_t i = 0; i < 3; ++i)
            {
                view_.vehicles.push_back(
                    std::shared_ptr<const registered_vehicle>{ std::shared_ptr<void>{}, &bench_.vehicle(i) });
            }
            state_ = bench_.fleet_state(4, { vehicle(0.0, 0.0), vehicle(-8.0, 0.0, 0.25), vehicle(-16.0, 0.0) });
            shapes_.actors = actor_boxes(run.actors);
            for (const auto& registered : view_.vehicles)
            {
                shapes_.vehicles.push_back(registered->contact_bvh);
            }
        }

        protocol::vehicle_state vehicle(const double x, const double y, const double yaw = 0.0) const
        {
            protocol::vehicle_state state;
            state.pose.position = bench_.road() + Eigen::Vector3d{ x, y, 0.0 };
            state.pose.orientation = Eigen::AngleAxisf{ static_cast<float>(yaw), Eigen::Vector3f::UnitZ() };
            return state;
        }

        wh::ideal_objects_reply objects(const wh::ideal_objects_request& request, const std::size_t host = 0) const
        {
            return ideal_objects_of(request, view_, host, state_, build_step_bvh(state_, shapes_));
        }

        static wh::ideal_objects_request request(const wh::occlusion_mode occlusion = wh::occlusion_mode::none)
        {
            return { .prefix = { .host_id = "host-a", .step_index = 4, .request_index = 2 }, .occlusion = occlusion };
        }

        protocol::entity_id actor(const std::size_t index) const
        {
            return view_.run->actors.actors()[index].entity;
        }

        static const wh::ideal_object* find(const wh::ideal_objects_reply& reply, const std::uint64_t track)
        {
            const auto found = std::ranges::find(reply.objects, track, &wh::ideal_object::track_id);
            return found != reply.objects.end() ? &*found : nullptr;
        }

        static runtime_configuration configuration()
        {
            runtime_configuration configuration = avis::tests::small_runtime_configuration();
            configuration.application_threads = 4;
            return configuration;
        }

        avis::runtime runtime_;
        sensors::sensor_model_registry models_;
        avis::tests::sensor_bench bench_{ models_ };
        std::unique_ptr<world_store> store_;
        run_view view_;
        composed_state state_;
        step_shapes shapes_;
    };
} // namespace

TEST_CASE_METHOD(objects_fixture, "ideal_objects gives the actors and the group's vehicles", "[world][unit]")
{
    const auto reply = objects(request());
    CHECK(reply.status == wh::request_status::ok);
    CHECK(reply.step_index == 4);
    CHECK(reply.simulation_time_ns == 4 * avis::tests::bench_step_ns);
    CHECK_FALSE(reply.effective_range.has_value());
    CHECK(reply.diagnostics.empty());
    REQUIRE(reply.objects.size() == 4); // three actors and host-b, not host-c's ghost

    const wh::ideal_object* car = find(reply, actor(0));
    REQUIRE(car != nullptr);
    CHECK(car->class_id == class_of("car"));
    CHECK(car->origin_type == wh::object_origin::stationary_actor);
    CHECK_THAT(car->centre.x(), WithinAbs(15.0, 1e-6)); // the vehicle frame
    CHECK_THAT(car->yaw, WithinAbs(0.5, 1e-5));
    CHECK(car->extent == Eigen::Vector3f{ 4.0F, 1.8F, 1.5F });
    CHECK(car->confidence == 1.0F);

    const wh::ideal_object* other = find(reply, vehicle_entity(1));
    REQUIRE(other != nullptr);
    CHECK(other->origin_type == wh::object_origin::hosted_vehicle);
    CHECK_THAT(other->yaw, WithinAbs(0.25, 1e-5));
    CHECK_THAT(other->centre.x(), WithinAbs(-8.0 + 1.2 * std::cos(0.25), 1e-5)); // its box's centre
    CHECK_THAT(other->centre.z(), WithinAbs(0.75, 1e-5));
    CHECK(find(reply, vehicle_entity(0)) == nullptr);
    CHECK(find(reply, vehicle_entity(2)) == nullptr);

    // host-c sees the actors only
    CHECK(objects(request(), 2).objects.size() == 3);

    wh::ideal_objects_request in_run = request();
    in_run.frame = wh::object_frame::run;
    const auto run_reply = objects(in_run, 1);
    const wh::ideal_object* in_run_car = find(run_reply, actor(0));
    REQUIRE(in_run_car != nullptr);
    CHECK((in_run_car->centre - (bench_.road() + Eigen::Vector3d{ 15.0, 0.0, 0.8 })).norm() < 1e-9);
}

TEST_CASE_METHOD(objects_fixture, "Filters: classes and range", "[world][unit]")
{
    wh::ideal_objects_request people = request();
    people.classes = { class_of("person") };
    const auto found = objects(people);
    REQUIRE(found.objects.size() == 1);
    CHECK(found.objects[0].track_id == actor(1));

    wh::ideal_objects_request near_by = request();
    near_by.range = 10.0F;
    const auto close = objects(near_by);
    REQUIRE(close.objects.size() == 1);
    CHECK(close.objects[0].track_id == vehicle_entity(1));
    CHECK(close.effective_range == 10.0F);

    // From elsewhere
    near_by.origin = protocol::pose{ .position = bench_.road() + Eigen::Vector3d{ 15.0, 2.0, 1.0 } };
    CHECK(objects(near_by).objects.size() == 2);
}

TEST_CASE_METHOD(
    objects_fixture, "The wall hides what's behind it, and occlusion limits the range to R", "[world][unit]")
{
    const auto seen = objects(request(wh::occlusion_mode::mesh));
    CHECK(find(seen, actor(0)) != nullptr);
    CHECK(find(seen, actor(1)) != nullptr);
    CHECK(find(seen, vehicle_entity(1)) != nullptr); // past the own vehicle, which hides nothing
    CHECK(find(seen, actor(2)) == nullptr); // behind the wall
    CHECK(seen.effective_range == 100.0F);
    REQUIRE(seen.diagnostics.size() == 1);
    CHECK(seen.diagnostics[0].severity == protocol::severity::warning);
    CHECK_THAT(seen.diagnostics[0].message, ContainsSubstring("active radius"));

    // Within R nothing is limited
    wh::ideal_objects_request within = request(wh::occlusion_mode::mesh);
    within.range = 50.0F;
    const auto unlimited = objects(within);
    CHECK(unlimited.effective_range == 50.0F);
    CHECK(unlimited.diagnostics.empty());

    // From inside the building it's visible, and the road isn't; min_visible 0 asks for nothing
    wh::ideal_objects_request inside = request(wh::occlusion_mode::mesh);
    inside.origin = protocol::pose{ .position = bench_.road() + Eigen::Vector3d{ -6.0, 13.0, 1.8 } };
    CHECK(find(objects(inside), actor(2)) != nullptr);
    CHECK(find(objects(inside), actor(0)) == nullptr);
    within.min_visible = 0.0F;
    CHECK(find(objects(within), actor(2)) != nullptr);

    // The car hides a vehicle right behind it from a low origin
    wh::ideal_objects_request low = request(wh::occlusion_mode::mesh);
    low.min_visible = 1.0F;
    state_.vehicles[1].state = vehicle(18.5, 0.0);
    low.origin = protocol::pose{ .position = bench_.road() + Eigen::Vector3d{ 8.0, 0.0, 0.6 } };
    CHECK(find(objects(low), vehicle_entity(1)) == nullptr);
    CHECK(find(objects(low), actor(0)) != nullptr);
}

TEST_CASE_METHOD(objects_fixture, "Noise is seeded by the host, the step, the request and the object", "[world][unit]")
{
    wh::ideal_objects_request noisy = request();
    noisy.noise = wh::object_noise{
        .position_stddev = 0.5F, .yaw_stddev = 0.1F, .dropout_probability = 0.0F, .size_bias_stddev = 0.2F
    };
    const auto bytes = [](const wh::ideal_objects_reply& reply)
    {
        auto frame = network::encode_message(0, reply);
        REQUIRE(frame.has_value());
        return std::vector<std::byte>{ frame->span().begin(), frame->span().end() };
    };
    const auto first = objects(noisy);
    CHECK(bytes(first) == bytes(objects(noisy)));
    const auto truth = objects(request());
    const wh::ideal_object* exact = find(truth, actor(0));
    const wh::ideal_object* with_noise = find(first, actor(0));
    CHECK((exact->centre - with_noise->centre).norm() > 1e-3);
    CHECK((exact->centre - with_noise->centre).norm() < 5.0);
    CHECK(exact->yaw != with_noise->yaw);

    // Another request or step: other noise, the same size bias
    for (const bool other_step : { false, true })
    {
        wh::ideal_objects_request changed = noisy;
        changed.prefix.step_index += other_step ? 1 : 0;
        changed.prefix.request_index += other_step ? 0 : 1;
        const auto reply = objects(changed);
        CHECK(find(reply, actor(0))->centre != with_noise->centre);
        CHECK(find(reply, actor(0))->extent == with_noise->extent);
    }
    // Another host: another bias
    CHECK(find(objects(noisy, 1), actor(0))->extent != with_noise->extent);
    // An object's noise doesn't depend on the others
    wh::ideal_objects_request filtered = noisy;
    filtered.classes = { class_of("person") };
    CHECK(find(objects(filtered), actor(1))->centre == find(first, actor(1))->centre);

    noisy.noise = wh::object_noise{ .dropout_probability = 1.0F };
    CHECK(objects(noisy).objects.empty());
    noisy.noise = wh::object_noise{ .dropout_probability = 0.25F };
    std::size_t kept = 0;
    for (std::uint32_t i = 0; i < 500; ++i)
    {
        noisy.prefix.request_index = i;
        kept += objects(noisy).objects.size();
    }
    CHECK_THAT(static_cast<double>(kept) / 2000.0, WithinAbs(0.75, 0.05));
    CHECK(objects(noisy).objects.at(0).confidence == 0.75F);
}

TEST_CASE("A recorded actor's motion is its track's", "[world][unit]")
{
    world_actor actor;
    // 10 m/s, then 1 m/s² from 1 s on, at 10 Hz
    for (int i = 0; i <= 20; ++i)
    {
        const double t = 0.1 * i;
        const double x = t <= 1.0 ? 10.0 * t : 10.0 + 10.0 * (t - 1.0) + 0.5 * (t - 1.0) * (t - 1.0);
        actor.track.push_back(
            { .time_ns = i * 100'000'000LL, .pose = { .translation = Eigen::Vector3d{ x, 0.0, 0.0 } } });
    }
    const actor_motion steady = motion_of(actor, 500'000'000);
    CHECK_THAT(steady.velocity.x(), WithinAbs(10.0, 1e-9));
    CHECK_THAT(steady.acceleration.x(), WithinAbs(0.0, 1e-9));
    const actor_motion speeding = motion_of(actor, 1'500'000'000);
    CHECK_THAT(speeding.velocity.x(), WithinAbs(10.5, 1e-9));
    CHECK_THAT(speeding.acceleration.x(), WithinAbs(1.0, 1e-9));
    // At an end, one-sided and without acceleration; past it, the end's
    CHECK_THAT(motion_of(actor, 0).velocity.x(), WithinAbs(10.0, 1e-9));
    CHECK(motion_of(actor, 0).acceleration.isZero());
    CHECK(motion_of(actor, -5).velocity == motion_of(actor, 0).velocity);
    CHECK(motion_of(world_actor{}, 0).velocity.isZero());
}

// ---- In a run

TEST_CASE_METHOD(
    requests_fixture, "ideal_objects sees state k−1 in phase 1 and k in phase 2, and is published", "[world][unit]")
{
    struct seen
    {
        std::uint64_t step = 0;
        double other_x = 0.0;
        wh::request_status status = wh::request_status::ok;
    };
    std::map<std::pair<std::uint64_t, bool>, seen> answers; // by step and whether in phase 2
    wh::ideal_objects_request request{ .occlusion = wh::occlusion_mode::none, .frame = wh::object_frame::run };
    request.noise = wh::object_noise{ .position_stddev = 0.0F };
    request.classes = { class_of("car") };
    const auto ask_objects = [&](const std::size_t host, const std::uint64_t k, const std::uint32_t index)
    {
        request.prefix = { .host_id = id(host), .step_index = k, .request_index = index };
        return ask<wh::ideal_objects_reply>("ideal_objects", request);
    };
    on_phase_ = [&](const std::size_t host, const wh::host_phase phase, const std::uint64_t k)
    {
        if (host != 0)
        {
            return;
        }
        const bool observing = phase == wh::host_phase::observe;
        const auto reply = ask_objects(0, k, observing ? 1 : 0);
        seen& answer = answers[{ k, observing }];
        answer.status = reply.status;
        answer.step = reply.step_index;
        const auto other = std::ranges::find(reply.objects, vehicle_entity(1), &wh::ideal_object::track_id);
        if (other != reply.objects.end())
        {
            answer.other_x = other->centre.x();
        }
    };
    start({ {}, { .spawn = "on_drawn" } });
    CHECK(ask_objects(0, 0, 0).status == wh::request_status::invalid_request); // no step in progress
    std::vector<std::vector<std::byte>> streamed;
    for (std::uint64_t k = 0; k < 3; ++k)
    {
        CAPTURE(k);
        sink_.clear();
        const control::step_result result = step(k);
        REQUIRE(result.status == control::step_status::ok);
        CHECK(uses(events(), "ideal_objects") == 1);

        // The records, last in the World's range, in request-index order
        const auto messages = sink_.messages();
        std::vector<wh::ideal_objects_record> records;
        std::vector<std::uint64_t> sequences;
        for (const auto& message : messages)
        {
            if (message.destination == "objects/host-a")
            {
                auto record = network::decode_message<wh::ideal_objects_record>(message.bytes);
                REQUIRE(record.has_value());
                records.push_back(std::move(record->second));
                sequences.push_back(message.sequence);
            }
        }
        const std::size_t expected = k == 0 ? 1 : 2; // phase 1 of step 0 has no state
        REQUIRE(records.size() == expected);
        CHECK(records.back().request.prefix.request_index == 1);
        CHECK(records.back().reply.step_index == k);
        CHECK(sequences.back() + 1 == result.sources[0].stream_end);
        CHECK(messages.back().destination == "objects/host-a");
        CHECK(result.sources[0].stream_end - result.sources[0].stream_first == messages.size());
    }
    CHECK(answers.at({ 0, false }).status == wh::request_status::failed);
    for (std::uint64_t k = 1; k < 3; ++k)
    {
        CAPTURE(k);
        CHECK(answers.at({ k, false }).step == k - 1);
        CHECK(answers.at({ k, true }).step == k);
        // 1 m/s: 2 cm per step; a request in phase 1 doesn't see the other at t_k
        CHECK_THAT(answers.at({ k, true }).other_x - answers.at({ k, false }).other_x, WithinAbs(0.02, 1e-9));
        CHECK(answers.at({ k, false }).other_x == answers.at({ k - 1, true }).other_x);
    }

    // A retry publishes the same again, and nobody is asked
    const auto before = sink_.messages();
    sink_.clear();
    on_phase_ = {};
    std::promise<control::step_result> replayed;
    executor_->replay(
        { .step_index = 2, .simulation_time_ns = 2 * avis::tests::synthetic_step_ns },
        [&replayed](control::step_result result) { replayed.set_value(std::move(result)); });
    (void)replayed.get_future().get();
    CHECK(sink_.messages() == before);

    // Not another step's
    on_phase_ = [&](const std::size_t host, wh::host_phase, const std::uint64_t k)
    {
        if (host == 0)
        {
            CHECK(ask_objects(0, k + 1, 0).status == wh::request_status::invalid_request);
            CHECK(ask_objects(0, k - 1, 0).status == wh::request_status::invalid_request);
        }
    };
    sink_.clear();
    REQUIRE(step(3).status == control::step_status::ok);
    CHECK(uses(events(), "ideal_objects") == 0);
}
