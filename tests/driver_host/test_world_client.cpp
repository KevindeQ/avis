// A model's World requests and the tile cache (docs/tasks/20-driver-host.md §20.5): the client against task 13.13's
// fake World on loopback sessions, and the cache with scripted fetches.

#include "driver_host/model/request_error.h"
#include "driver_host/tile_payload_cache.h"
#include "driver_host/world_connection.h"
#include "driver_host/zenoh_world_client.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/geo/cell_id.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/protocol/world_host/registration.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis::driver_host;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace tests = avis::tests;
    namespace keys = avis::network::keys;
    namespace protocol = avis::network::protocol;
    namespace pw = avis::network::protocol::world;
    namespace wh = avis::network::protocol::world_host;
    using avis::geo::cell_id;
    using keys::world_method;
    using model::request_error_kind;

    constexpr std::string_view session_id = "0123456789abcdef";
    constexpr std::string_view host_id = "host-a";
    constexpr std::string_view world_id = "world-0";

    const cell_id leaf = cell_id::containing({ .latitude_deg = 49.0, .longitude_deg = 8.4 }, avis::geo::leaf_level);
    const cell_id anchor = leaf.ancestor(avis::geo::anchor_level);

    std::string key_of(const std::uint64_t hash, const keys::tile_filter filter = keys::tile_filter::all)
    {
        return tests::checked_key(keys::world_tile(world_id, leaf.value(), avis::geo::leaf_level, hash, filter));
    }

    keys::tile_key parsed(const std::string& key)
    {
        auto parts = keys::parse_world_tile(key);
        REQUIRE(parts);
        return *parts;
    }

    // `vertices` sets the size
    wh::tile_payload payload(const float height, const std::size_t vertices = 3)
    {
        wh::tile_payload tile{ .positions = { { 0, 0, height }, { 1, 0, height }, { 0, 1, height } },
                               .indices = { 0, 1, 2 },
                               .face_class = { 4 },
                               .face_material = { 5 },
                               .face_filled = { 1 } };
        tile.positions.resize(vertices, Eigen::Vector3f::Zero());
        return tile;
    }

    wh::tile_handle handle_of(const std::uint64_t hash, const keys::tile_filter filter = keys::tile_filter::all)
    {
        return { .tile_id = leaf.value(),
                 .anchor_cell = anchor.value(),
                 .hash = hash,
                 .origin = { 1.0, 2.0, 3.0 },
                 .bounds_min = { 0.0, 0.0, 0.0 },
                 .bounds_max = { 9.0, 9.0, 9.0 },
                 .key = key_of(hash, filter) };
    }

    protocol::tile_anchor anchor_transform()
    {
        return { .anchor_cell = anchor.value(), .translation = { 100.0, 0.0, 0.0 } };
    }

    template<typename T>
    bool is(const avis::result<T>& outcome, const request_error_kind kind)
    {
        return !outcome && model::is_error(outcome.error(), kind);
    }

    class world_client_fixture : public tests::network_fixture
    {
    protected:
        world_client_fixture()
        {
            open_sessions(1, 1);
        }

        // A World that has loaded a run and whose only host has registered
        void start(tests::fake_world_options options, const wh::privileged_switches privileged = {})
        {
            world_process = std::make_unique<tests::fake_world>(world(), std::move(options));
            presence.emplace(
                tests::make_liveliness(workbench(), tests::checked_key(keys::workbench_liveliness(session_id))));
            settle();
            tests::wait_until_declarations_arrive(workbench(), world());
            REQUIRE(
                call<pw::connect_reply>(
                    keys::world_rpc(world_id, keys::discovery_method::connect),
                    pw::connect_request{ .protocol_major = 1, .session_id = std::string{ session_id } })
                    .status == protocol::connect_status::ok);
            settle();
            REQUIRE(
                call<pw::load_reply>(
                    keys::session_world_rpc(session_id, world_id, world_method::load),
                    pw::load_request{
                        .timestep_ns = 20'000'000,
                        .hosts = { { .host_id = std::string{ host_id }, .visibility_group = "shared" } } })
                    .status == pw::load_status::ok);
            tests::wait_until_declarations_arrive(world(), host());
            connection.emplace(host(), std::string{ session_id }, std::string{ world_id }, stop.get_token());
            const auto registered = connection->ask<wh::register_vehicle_reply>(
                world_method::register_vehicle,
                wh::register_vehicle_request{ .host_id = std::string{ host_id },
                                              .world_host_api_major = avis::network::world_host_api.major,
                                              .world_host_api_minor = avis::network::world_host_api.minor,
                                              .contact_mesh = { 1, 2, 3 },
                                              .privileged = privileged });
            REQUIRE(registered);
            REQUIRE(registered->status == wh::register_status::ok);
            make_client();
        }

        // A new run, as far as the client goes
        void make_client()
        {
            client = std::make_unique<zenoh_world_client>(*connection, tiles, std::string{ host_id });
        }

        template<typename Reply, typename Request>
        Reply call(avis::result<std::string> key, const Request& request)
        {
            return tests::call<Reply>(workbench(), tests::checked_key(std::move(key)), request, 10s);
        }

        tests::temporary_directory cache_directory;
        tile_payload_cache tiles{ cache_directory.path(), 1 << 20 };
        stdexec::inplace_stop_source stop;
        std::unique_ptr<tests::fake_world> world_process;
        std::optional<avis::network::liveliness_token> presence;
        std::optional<world_connection> connection;
        std::unique_ptr<zenoh_world_client> client;
    };

    // The frame a World would reply with, and how often it was asked
    struct scripted_fetch
    {
        wh::tile_payload tile;
        int count = 0;

        avis::result<avis::network::message_buffer> operator()()
        {
            ++count;
            return avis::network::encode_message(0, tile);
        }
    };
} // namespace

TEST_CASE_METHOD(world_client_fixture, "World requests are counted from 0 in each step", "[driver_host]")
{
    start({});
    const std::vector points{ Eigen::Vector3d{ 1.0, 2.0, 3.0 }, Eigen::Vector3d{ 4.0, 5.0, 6.0 } };
    const auto ask = [&] { return client->ground(points).has_value(); };

    REQUIRE(ask()); // while loading
    client->begin_phase(0);
    CHECK(client->request_count() == 0);
    REQUIRE(ask());
    client->begin_phase(1); // advance
    REQUIRE(ask());
    REQUIRE(client->ideal_objects({}));
    CHECK(client->request_count() == 2);
    client->begin_phase(1); // observe
    CHECK(client->request_count() == 0);
    REQUIRE(ask());
    CHECK(is(client->route(std::nullopt, false), request_error_kind::not_found)); // counts as well
    CHECK(client->request_count() == 2);
    client->begin_phase(2);
    REQUIRE(ask());

    std::vector<std::pair<std::uint64_t, std::uint32_t>> indices;
    for (const tests::world_request_record& request : world_process->requests())
    {
        CHECK(request.prefix.host_id == host_id);
        indices.emplace_back(request.prefix.step_index, request.prefix.request_index);
    }
    CHECK(
        indices == std::vector<std::pair<std::uint64_t, std::uint32_t>>{
                       { 0, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 1, 2 }, { 1, 3 }, { 2, 0 } });
}

TEST_CASE_METHOD(world_client_fixture, "the world services' answers", "[driver_host]")
{
    tests::fake_world_options options;
    options.world_info = []
    {
        return wh::world_info_reply{
            .name = "synthetic",
            .provenance = "test",
            .run_frame = { .anchor_cell = anchor.value(), .origin_wgs84 = { 49.0, 8.4, 0.0 } },
            .extent = { leaf.value() },
            .classes = { { .id = 4, .name = "road", .ground = true, .drivable = true, .slope_limit = 0.5f } },
            .h_up = 3.0f,
            .materials = { { .class_id = 4, .friction = 0.9f } },
            .accuracies = { { .tile_id = leaf.value(), .horizontal = 0.1f, .vertical = 0.2f } }
        };
    };
    options.ground = [](const wh::ground_request& request)
    {
        wh::ground_reply reply;
        for (const Eigen::Vector3d& point : std::get<wh::ground_points>(request.query).points)
        {
            reply.samples.push_back(
                point.x() < 0.0 ?
                    wh::ground_sample{ .no_ground = true } :
                    wh::ground_sample{ .height = point.x(), .class_id = 4, .material = 4, .drivable = true });
        }
        return reply;
    };
    options.route = [](const wh::route_request& request)
    {
        wh::route_reply reply{ .name = request.name.value_or("assigned"),
                               .points = { { 0, 0, 0 }, { 10, 0, 0 } },
                               .speed_hints = { 5.0f, 6.0f },
                               .length = 10.0 };
        if (request.timed)
        {
            reply.poses = { { .time_ns = 7, .pose = { .position = { 1, 2, 3 } } } };
        }
        return reply;
    };
    start(std::move(options));

    const auto info = client->world_info();
    REQUIRE(info);
    CHECK(info->name == "synthetic");
    CHECK(info->run_frame.anchor == anchor);
    CHECK(info->extent == std::vector{ leaf });
    REQUIRE(info->classes.size() == 1);
    CHECK(info->classes[0].drivable);
    CHECK(info->classes[0].slope_limit == 0.5f);
    CHECK(info->h_up == 3.0f);
    CHECK(info->materials.at(0).friction == 0.9f);
    CHECK(info->accuracies.at(0).vertical == 0.2f);

    const auto ground = client->ground(std::vector{ Eigen::Vector3d{ 5, 0, 0 }, Eigen::Vector3d{ -5, 0, 0 } });
    REQUIRE(ground);
    REQUIRE(ground->size() == 2);
    REQUIRE((*ground)[0]);
    CHECK((*ground)[0]->height == 5.0);
    CHECK((*ground)[0]->drivable);
    CHECK_FALSE((*ground)[1]);

    const auto assigned = client->route(std::nullopt, false);
    REQUIRE(assigned);
    CHECK(assigned->name == "assigned");
    CHECK(assigned->points.size() == 2);
    CHECK(assigned->speed_hints == std::vector{ 5.0f, 6.0f });
    CHECK(assigned->poses.empty());
    const auto timed = client->route("recorded_drive", true);
    REQUIRE(timed);
    CHECK(timed->name == "recorded_drive");
    REQUIRE(timed->poses.size() == 1);
    CHECK(timed->poses[0].time_ns == 7);
    CHECK(timed->poses[0].pose.position == Eigen::Vector3d{ 1, 2, 3 });
}

TEST_CASE_METHOD(world_client_fixture, "ideal objects, asked for and answered", "[driver_host]")
{
    auto seen = std::make_shared<std::optional<wh::ideal_objects_request>>();
    tests::fake_world_options options;
    options.ideal_objects = [seen](const wh::ideal_objects_request& request)
    {
        *seen = request;
        return wh::ideal_objects_reply{ .step_index = 3,
                                        .simulation_time_ns = 60,
                                        .effective_range = 80.0f,
                                        .objects = { { .track_id = 9,
                                                       .class_id = 1,
                                                       .centre = { 10, 1, 0.5 },
                                                       .yaw = 0.25f,
                                                       .origin_type = wh::object_origin::hosted_vehicle } } };
    };
    start(std::move(options));
    client->begin_phase(4);
    const auto objects = client->ideal_objects(
        { .origin = model::pose{ .position = { 1, 2, 3 } },
          .range = 100.0f,
          .classes = { 1, 2 },
          .occlusion = model::occlusion_mode::none,
          .min_visible = 0.3f,
          .frame = model::object_frame::run,
          .noise = model::object_noise{ .dropout_probability = 0.1f } });
    REQUIRE(objects);
    CHECK(objects->step_index == 3);
    CHECK(objects->time_ns == 60);
    CHECK(objects->effective_range == 80.0f);
    REQUIRE(objects->objects.size() == 1);
    CHECK(objects->objects[0].track_id == 9);
    CHECK(objects->objects[0].yaw == 0.25f);
    CHECK(objects->objects[0].origin == model::object_origin::hosted_vehicle);

    REQUIRE(*seen);
    const wh::ideal_objects_request& request = **seen;
    CHECK(request.prefix == wh::request_prefix{ .host_id = std::string{ host_id }, .step_index = 4 });
    REQUIRE(request.origin);
    CHECK(request.origin->position == Eigen::Vector3d{ 1, 2, 3 });
    CHECK(request.range == 100.0f);
    CHECK(request.classes == std::vector<std::uint8_t>{ 1, 2 });
    CHECK(request.occlusion == wh::occlusion_mode::none);
    CHECK(request.min_visible == 0.3f);
    CHECK(request.frame == wh::object_frame::run);
    REQUIRE(request.noise);
    CHECK(request.noise->dropout_probability == 0.1f);
}

TEST_CASE_METHOD(world_client_fixture, "privileged requests the setup switched off are refused", "[driver_host]")
{
    start({}, { .world_geometry = false, .ideal_objects = false });
    const auto objects = client->ideal_objects({});
    REQUIRE(is(objects, request_error_kind::refused));
    CHECK_THAT(objects.error().message, ContainsSubstring("switched off"));
    CHECK(
        is(client->world_geometry(model::circle{ .radius = 5.0f }, model::tile_filter::all, 0),
           request_error_kind::refused));
    CHECK(client->world_info().has_value() == false); // the fake's default has no run frame: not a refusal
    CHECK(is(client->world_info(), request_error_kind::failed));
    CHECK(client->ground(std::vector{ Eigen::Vector3d{ 0, 0, 0 } }));
}

TEST_CASE_METHOD(world_client_fixture, "a tile is fetched once", "[driver_host]")
{
    auto seen = std::make_shared<std::optional<wh::world_geometry_request>>();
    tests::fake_world_options options;
    options.tiles = { { key_of(0xabc), payload(1.0f) }, { key_of(0xdef, keys::tile_filter::ground), payload(2.0f) } };
    options.world_geometry = [seen](const wh::world_geometry_request& request)
    {
        *seen = request;
        return wh::world_geometry_reply{ .tiles = { handle_of(0xabc) }, .anchors = { anchor_transform() } };
    };
    options.ground = [](const wh::ground_request&)
    {
        return wh::ground_reply{ .tiles = { handle_of(0xdef, keys::tile_filter::ground) },
                                 .anchors = { anchor_transform() } };
    };
    start(std::move(options));

    const auto geometry =
        client->world_geometry(model::circle{ .centre = { 1, 2, 3 }, .radius = 50.0f }, model::tile_filter::all, 0);
    REQUIRE(geometry);
    REQUIRE(geometry->size() == 1);
    const model::tile_handle handle = geometry->front();
    CHECK(handle.tile == leaf);
    CHECK(handle.anchor == anchor);
    CHECK(handle.mesh_to_run().apply(Eigen::Vector3d::Zero()) == Eigen::Vector3d{ 101.0, 2.0, 3.0 });
    REQUIRE(*seen);
    CHECK(std::get<wh::circle>((*seen)->region).radius == 50.0f);
    CHECK((*seen)->filter == keys::tile_filter::all);
    CHECK((*seen)->known_keys.empty());

    const auto mesh = client->tile(handle);
    REQUIRE(mesh);
    CHECK((*mesh)->positions.at(1) == Eigen::Vector3f{ 1, 0, 1 });
    CHECK((*mesh)->face_class == std::vector<std::uint8_t>{ 4 });
    CHECK((*mesh)->face_filled == std::vector<std::uint8_t>{ 1 });
    const auto again = client->tile(handle);
    REQUIRE(again);
    CHECK(*again == *mesh);
    CHECK(world_process->tile_fetches() == std::vector{ key_of(0xabc) });

    // A corridor's tiles come with their meshes
    const std::vector polyline{ Eigen::Vector3d{ 0, 0, 0 }, Eigen::Vector3d{ 10, 0, 0 } };
    const auto corridor = client->ground_corridor(polyline, 4.0f);
    REQUIRE(corridor);
    REQUIRE(corridor->size() == 1);
    CHECK((*corridor)[0].mesh->positions.at(0).z() == 2.0f);
    REQUIRE(client->ground_corridor(polyline, 4.0f));
    CHECK(world_process->tile_fetches().size() == 2);
    CHECK(client->request_count() == 3); // no tile fetch among them

    // The next run has the payloads, but needs handles of its own
    make_client();
    CHECK(is(client->tile(handle), request_error_kind::invalid_request));
    REQUIRE(client->world_geometry(model::circle{ .radius = 50.0f }, model::tile_filter::all, 0));
    CHECK(client->tile(handle));
    CHECK(world_process->tile_fetches().size() == 2);

    // So does the next process
    tile_payload_cache later{ cache_directory.path(), 1 << 20 };
    scripted_fetch fetch;
    const auto stored = later.get(parsed(handle.key), std::ref(fetch));
    REQUIRE(stored);
    CHECK((*stored)->positions == (*mesh)->positions);
    CHECK(fetch.count == 0);
}

TEST_CASE_METHOD(world_client_fixture, "tile keys are only the World's", "[driver_host]")
{
    auto handles =
        std::make_shared<std::vector<wh::tile_handle>>(std::vector{ handle_of(0xdef, keys::tile_filter::ground) });
    tests::fake_world_options options;
    options.tiles = { { key_of(0xdef, keys::tile_filter::ground), payload(1.0f) },
                      { key_of(0xdef, keys::tile_filter::all), payload(1.0f) } };
    options.ground = [handles](const wh::ground_request&)
    { return wh::ground_reply{ .tiles = *handles, .anchors = { anchor_transform() } }; };
    start(std::move(options));
    const std::vector polyline{ Eigen::Vector3d{ 0, 0, 0 } };

    // A model that changes a corridor key's filter doesn't get the mesh
    const auto corridor = client->ground_corridor(polyline, 4.0f);
    REQUIRE(corridor);
    REQUIRE(corridor->size() == 1);
    model::tile_handle changed = corridor->front().handle;
    changed.key = key_of(0xdef, keys::tile_filter::all);
    CHECK(is(client->tile(changed), request_error_kind::invalid_request));
    changed.key = "../elsewhere";
    CHECK(is(client->tile(changed), request_error_kind::invalid_request));
    CHECK(world_process->tile_fetches().size() == 1);

    // Nor does a World that answers with other keys, or without the anchors
    handles->front() = handle_of(0xdef, keys::tile_filter::all);
    CHECK(is(client->ground_corridor(polyline, 4.0f), request_error_kind::failed));
    handles->front() = handle_of(0xdef, keys::tile_filter::ground);
    handles->front().anchor_cell = anchor.parent().value();
    CHECK(is(client->ground_corridor(polyline, 4.0f), request_error_kind::failed));

    // A tile the World doesn't have after all
    handles->front() = handle_of(0x123, keys::tile_filter::ground);
    CHECK(is(client->ground_corridor(polyline, 4.0f), request_error_kind::failed));
}

TEST_CASE_METHOD(world_client_fixture, "answers that aren't any", "[driver_host]")
{
    tests::fake_world_options options;
    options.ground = [](const wh::ground_request&) { return wh::ground_reply{}; };
    options.route = [](const wh::route_request&)
    { return wh::route_reply{ .points = { { 0, 0, 0 } }, .speed_hints = { 1.0f, 2.0f } }; };
    start(std::move(options));
    CHECK(is(client->ground(std::vector{ Eigen::Vector3d{ 0, 0, 0 } }), request_error_kind::failed));
    CHECK(is(client->route(std::nullopt, false), request_error_kind::failed));

    world_process.reset();
    tests::wait_until_declarations_arrive(world(), host());
    CHECK(is(client->ground(std::vector{ Eigen::Vector3d{ 0, 0, 0 } }), request_error_kind::unreachable));
    stop.request_stop();
    CHECK(is(client->route(std::nullopt, false), request_error_kind::unreachable));
}

TEST_CASE_METHOD(tests::runtime_fixture, "a tile cache over its limit evicts the oldest", "[driver_host][unit]")
{
    const tests::temporary_directory directory;
    const std::string first = key_of(1);
    const std::string second = key_of(2);
    const std::string third = key_of(3);
    scripted_fetch fetch{ .tile = payload(1.0f, 1000) };
    std::uint64_t one = 0;
    {
        tile_payload_cache probe{ directory.path() / "probe", 1 << 20 };
        REQUIRE(probe.get(parsed(first), std::ref(fetch)));
        one = probe.disk_size();
        CHECK(one > 12'000);
    }
    fetch.count = 0;
    const std::filesystem::path files = directory.path() / L"tiles 世";
    const auto stored = [&](const std::string& key)
    {
        for (const auto& entry : std::filesystem::directory_iterator{ files })
        {
            if (entry.path().filename().string().starts_with(std::format("{:016x}-", parsed(key).hash)))
            {
                return true;
            }
        }
        return false;
    };

    {
        // Two fit, on disk; one in memory
        tile_payload_cache cache{ files, 2 * one, 1 };
        REQUIRE(cache.get(parsed(first), std::ref(fetch)));
        REQUIRE(cache.get(parsed(second), std::ref(fetch)));
        REQUIRE(cache.get(parsed(first), std::ref(fetch))); // from disk, and now the second is the oldest
        CHECK(fetch.count == 2);
        REQUIRE(cache.get(parsed(third), std::ref(fetch)));
        CHECK(fetch.count == 3);
        CHECK(cache.disk_size() == 2 * one);
        CHECK(stored(first));
        CHECK_FALSE(stored(second));
        CHECK(stored(third));
        REQUIRE(cache.get(parsed(second), std::ref(fetch))); // the first goes
        CHECK(fetch.count == 4);
        CHECK_FALSE(stored(first));
    }

    // The order of use survives the process, and a lower limit applies at once
    {
        tile_payload_cache cache{ files, one };
        CHECK(cache.disk_size() == one);
        CHECK(stored(second));
        CHECK_FALSE(stored(third));
        REQUIRE(cache.get(parsed(second), std::ref(fetch)));
        CHECK(fetch.count == 4);
    }

    // A payload over the limit isn't kept on disk
    {
        tile_payload_cache cache{ files, one - 1 };
        CHECK(cache.disk_size() == 0);
        REQUIRE(cache.get(parsed(third), std::ref(fetch)));
        REQUIRE(cache.get(parsed(third), std::ref(fetch))); // in memory
        CHECK(fetch.count == 5);
        CHECK(cache.disk_size() == 0);
    }
}

TEST_CASE_METHOD(tests::runtime_fixture, "damaged and unusable tile caches", "[driver_host][unit]")
{
    const tests::temporary_directory directory;
    const keys::tile_key key = parsed(key_of(1));
    scripted_fetch fetch{ .tile = payload(1.0f) };
    {
        tile_payload_cache cache{ directory.path(), 1 << 20 };
        REQUIRE(cache.get(key, std::ref(fetch)));
    }
    std::filesystem::path file;
    for (const auto& entry : std::filesystem::directory_iterator{ directory.path() })
    {
        file = entry.path();
    }
    CHECK(file.filename() == "0000000000000001-20-all.tile");

    SECTION("a byte that changed")
    {
        std::vector<std::byte> bytes = tests::read_file(file);
        bytes.back() ^= std::byte{ 1 };
        tests::write_file(file, bytes);
        tile_payload_cache cache{ directory.path(), 1 << 20 };
        REQUIRE(cache.get(key, std::ref(fetch)));
        CHECK(fetch.count == 2);
        tile_payload_cache repaired{ directory.path(), 1 << 20 };
        REQUIRE(repaired.get(key, std::ref(fetch)));
        CHECK(fetch.count == 2);
    }
    SECTION("an empty file")
    {
        tests::write_file(file, {});
        tile_payload_cache cache{ directory.path(), 1 << 20 };
        REQUIRE(cache.get(key, std::ref(fetch)));
        CHECK(fetch.count == 2);
    }
    SECTION("a file another process removed")
    {
        tile_payload_cache cache{ directory.path(), 1 << 20 };
        std::filesystem::remove(file);
        REQUIRE(cache.get(key, std::ref(fetch)));
        CHECK(fetch.count == 2);
    }
    SECTION("a directory that can't be made")
    {
        tile_payload_cache cache{ file / "tiles", 1 << 20 };
        REQUIRE(cache.get(key, std::ref(fetch)));
        REQUIRE(cache.get(key, std::ref(fetch)));
        CHECK(fetch.count == 2); // in memory
        CHECK(cache.disk_size() == 0);
    }
    SECTION("a reply that isn't a tile")
    {
        tile_payload_cache cache{ directory.path(), 1 << 20 };
        const keys::tile_key other = parsed(key_of(2));
        fetch.tile.indices = { 0, 1, 3 };
        auto mesh = cache.get(other, std::ref(fetch));
        REQUIRE_FALSE(mesh);
        CHECK(avis::network::is_error(mesh.error(), avis::network::protocol_error_kind::invalid_value));
        fetch.tile.indices = { 0, 1 };
        CHECK_FALSE(cache.get(other, std::ref(fetch)));
        fetch.tile = payload(1.0f);
        CHECK(cache.get(other, std::ref(fetch))); // nothing bad was kept
    }
}
