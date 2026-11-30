// The World's requests (docs/tasks/19-world.md §19.14, docs/design/02a-world-host-protocol.md §6, §7, §9, 02 §5.10) on
// the synthetic test world: the world services, the privilege gate and its markers, tile and asset fetches, captures,
// the request threads, and all of it over loopback sessions.

#include "world/gpu_sensors.h"
#include "world/record_hashes.h"
#include "world/recorded_pack.h"
#include "world/requests/request_dispatcher.h"
#include "world/requests/tile_handles.h"
#include "world/requests_fixture.h"
#include "world/routes.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/sensor_capturer.h"
#include "world/sensors/sensor_producer.h"

#include "avis/network/key_expressions.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/tile_payload.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace avis;
using namespace avis::world;
using avis::tests::requests_fixture;
using avis::tests::requests_session;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;
    namespace keys = network::keys;

    wh::request_prefix prefix(const std::uint64_t step = 0, const std::uint32_t index = 0, std::string host = "host-a")
    {
        return { .host_id = std::move(host), .step_index = step, .request_index = index };
    }

    std::vector<std::byte> file_bytes(const std::filesystem::path& path)
    {
        std::ifstream file{ path, std::ios::binary };
        const std::vector<char> text{ std::istreambuf_iterator<char>{ file }, {} };
        const auto bytes = std::as_bytes(std::span{ text });
        return { bytes.begin(), bytes.end() };
    }

    wh::circle around(const Eigen::Vector3d& centre, const float radius)
    {
        return { .centre = centre, .radius = radius };
    }

    // A lidar for captures without a GPU: one point at the sensor per tile and vehicle it sees
    sensors::sensor_model_descriptor counting_lidar()
    {
        class model final : public sensors::cpu_sensor_model
        {
        public:
            result<sensors::sensor_output> produce(const sensors::sensor_capture& capture) override
            {
                wh::lidar_points points;
                points.encoding = wh::lidar_encoding::float32;
                points.positions.resize(capture.state.active_tiles->tiles.size() + 100 * capture.state.vehicles.size());
                points.point_count = static_cast<std::uint32_t>(points.positions.size());
                CHECK(capture.host_index == capture.state.vehicles.size());
                sensors::sensor_output output;
                output.payload = std::move(points);
                return output;
            }
        };

        sensors::sensor_model_descriptor descriptor;
        descriptor.info.name = "counting_lidar";
        descriptor.info.version = "1";
        descriptor.info.kind = wh::sensor_kind::lidar;
        descriptor.info.pose_bindings = { wh::pose_binding::vehicle, wh::pose_binding::world };
        descriptor.info.parameters_schema =
            "avis_parameters: 1\nfields:\n  range: { type: number, default: 100.0, minimum: 1.0, unit: m }\n";
        descriptor.info.default_rate_hz = 10.0F;
        descriptor.tile_radius = [](std::string_view) { return std::optional{ 100.0 }; };
        descriptor.create = [](const sensors::sensor_creation&) -> result<sensors::sensor_model>
        { return sensors::sensor_model{ std::unique_ptr<sensors::cpu_sensor_model>{ std::make_unique<model>() } }; };
        return descriptor;
    }

    // Answers with what a test says
    class scripted_handler final : public message_handler<wh::world_info_request, wh::world_info_reply>
    {
    public:
        std::function<void(const wh::world_info_request& request)> on_request;
        bool laned = false;

        std::string_view name() const noexcept override
        {
            return "scripted";
        }

        std::optional<request_lane> lane_of(const wh::world_info_request& request) const override
        {
            return laned ? std::optional{ request_lane{ .name = request.prefix.host_id,
                                                        .step = request.prefix.step_index,
                                                        .index = request.prefix.request_index } } :
                           std::nullopt;
        }

        wh::world_info_reply reply_to(const wh::world_info_request& request) override
        {
            on_request(request);
            return {};
        }
    };

    network::message_buffer framed_request(const std::uint32_t index, std::string host = "host-a")
    {
        auto frame = network::encode_message(0, wh::world_info_request{ prefix(0, index, std::move(host)) });
        REQUIRE(frame.has_value());
        return std::move(*frame);
    }
} // namespace

// ---- The world services

TEST_CASE_METHOD(requests_fixture, "ground answers points with the ground rule", "[world][unit]")
{
    start();
    const Eigen::Vector3d spawn = executor_->summary()->hosts[0].initial_state.pose.position;
    std::vector<Eigen::Vector3d> points;
    for (int i = -20; i <= 20; ++i)
    {
        points.push_back(spawn + Eigen::Vector3d{ 0.5 * i, 0.7 * i, 0.3 });
    }
    points.push_back(spawn + Eigen::Vector3d{ 10'000.0, 0.0, 0.0 });
    const auto reply =
        ask<wh::ground_reply>("ground", wh::ground_request{ .prefix = prefix(), .query = wh::ground_points{ points } });
    REQUIRE(reply.status == wh::request_status::ok);
    const auto expected = geometry::ground_rule{ *store_ }.answer(points);
    REQUIRE(expected.has_value());
    REQUIRE(reply.samples.size() == points.size());
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        CAPTURE(i);
        CHECK(reply.samples[i].no_ground == (*expected)[i].no_ground);
        CHECK(reply.samples[i].height == (*expected)[i].height);
        CHECK(reply.samples[i].class_id == (*expected)[i].class_id);
        CHECK(reply.samples[i].drivable == (*expected)[i].drivable);
    }
    CHECK(reply.samples.back().no_ground);
    CHECK_FALSE(reply.samples[20].no_ground);

    // Nothing is marked
    REQUIRE(step(0).status == control::step_status::ok);
    CHECK(uses(events(), "ground") == 0);

    const auto stranger = ask<wh::ground_reply>(
        "ground", wh::ground_request{ .prefix = prefix(0, 0, "host-x"), .query = wh::ground_points{ points } });
    CHECK(stranger.status == wh::request_status::invalid_request);
    REQUIRE(stranger.diagnostics.size() == 1);
    CHECK(stranger.diagnostics[0].path == "prefix.host_id");
}

TEST_CASE_METHOD(requests_fixture, "A ground corridor gives ground-only tiles", "[world][unit]")
{
    start();
    const Eigen::Vector3d spawn = executor_->summary()->hosts[0].initial_state.pose.position;
    wh::ground_corridor corridor{ .corridor = { .polyline = { spawn, spawn + Eigen::Vector3d{ 15.0, 0.0, 0.0 } },
                                                .width = 4.0F } };
    const auto ask_corridor = [&]
    { return ask<wh::ground_reply>("ground", wh::ground_request{ .prefix = prefix(), .query = corridor }); };
    const auto reply = ask_corridor();
    REQUIRE(reply.status == wh::request_status::ok);
    CHECK(reply.samples.empty());
    REQUIRE_FALSE(reply.tiles.empty());
    REQUIRE(reply.anchors.size() == 1);
    CHECK(reply.anchors[0].anchor_cell == reply.tiles[0].anchor_cell);

    const world_asset::class_table& table = world_asset::avis_class_table();
    for (const wh::tile_handle& handle : reply.tiles)
    {
        CAPTURE(handle.key);
        CHECK(handle.key.ends_with("/ground"));
        CHECK((handle.bounds_min.array() <= handle.bounds_max.array()).all());
        const auto frame = ask("tile", handle.key);
        REQUIRE(frame.has_value());
        const auto payload = network::decode_message<wh::tile_payload>(frame->span());
        REQUIRE(payload.has_value());
        REQUIRE_FALSE(payload->second.face_class.empty());
        CHECK(
            std::ranges::all_of(
                payload->second.face_class, [&](const std::uint8_t id) { return table.is_ground(id) || id == 0; }));
    }

    // What the host has isn't handed out again
    for (const wh::tile_handle& handle : reply.tiles)
    {
        corridor.known_keys.push_back(handle.key);
    }
    const auto again = ask_corridor();
    CHECK(again.status == wh::request_status::ok);
    CHECK(again.tiles.empty());
    CHECK(again.anchors.empty());

    corridor.corridor.polyline.clear();
    CHECK(ask_corridor().status == wh::request_status::invalid_request);
    corridor.corridor.polyline = { spawn };
    corridor.lod = 12;
    const auto wrong_lod = ask_corridor();
    CHECK(wrong_lod.status == wh::request_status::invalid_request);
    CHECK(wrong_lod.diagnostics.at(0).path == "query.lod");
}

TEST_CASE_METHOD(requests_fixture, "A region's tiles are those its shape meets", "[world][unit]")
{
    start();
    const loaded_run& run = *executor_->view()->run;
    const Eigen::Vector3d spawn = executor_->summary()->hosts[0].initial_state.pose.position;
    const auto tiles = [&](const wh::region& region)
    { return tile_handles(run, region, 0, keys::tile_filter::all, "world-0", {}).tiles.size(); };
    const std::size_t all = run.pack->index().tiles_near(spawn, 1'000.0, run.frame).size();
    CHECK(tiles(around(spawn, 1'000.0F)) == all);
    CHECK(tiles(around(spawn + Eigen::Vector3d{ 5'000.0, 0.0, 0.0 }, 10.0F)) == 0);
    for (const float radius : { 0.0F, 5.0F, 15.0F, 30.0F })
    {
        CAPTURE(radius);
        const std::size_t expected = run.pack->index().tiles_near(spawn, radius, run.frame).size();
        CHECK(tiles(around(spawn, radius)) == expected);
        // A corridor of one point is a circle of half its width
        CHECK(tiles(wh::corridor{ .polyline = { spawn }, .width = 2.0F * radius }) == expected);
    }
    // A long segment whose ends are far outside crosses the world
    CHECK(
        tiles(
            wh::corridor{ .polyline = { spawn - Eigen::Vector3d{ 3'000.0, 0.0, 0.0 },
                                        spawn + Eigen::Vector3d{ 3'000.0, 0.0, 0.0 } },
                          .width = 1.0F }) >= 1);
}

TEST_CASE_METHOD(requests_fixture, "world_info describes the world", "[world][unit]")
{
    start();
    const auto reply = ask<wh::world_info_reply>("world_info", wh::world_info_request{ prefix() });
    REQUIRE(reply.status == wh::request_status::ok);
    const world_asset::manifest manifest = avis::tests::synthetic_manifest();
    CHECK(reply.name == manifest.name);
    CHECK_THAT(reply.provenance, ContainsSubstring(manifest.main_drive().recording_id));
    CHECK(reply.extent.size() == 4);
    CHECK(reply.tile_level == 20);
    CHECK(reply.h_up == 2.0F);
    CHECK(reply.h_down == 5.0F);
    CHECK(reply.classes.size() == world_asset::avis_class_table().classes().size());
    const auto road = std::ranges::find(reply.classes, "road", &wh::world_class::name);
    REQUIRE(road != reply.classes.end());
    CHECK(road->drivable);
    CHECK_THAT(road->slope_limit, WithinAbs(0.5236, 1e-3));
    const auto material = std::ranges::find(reply.materials, road->id, &wh::world_material::class_id);
    REQUIRE(material != reply.materials.end());
    CHECK_THAT(material->friction, WithinAbs(0.8, 1e-6));
    CHECK(reply.accuracies.size() == manifest.tile_quality.size());
}

TEST_CASE_METHOD(requests_fixture, "A timed route gives the recorded poses", "[world][unit]")
{
    start();
    const auto reply =
        ask<wh::route_reply>("route", wh::route_request{ .prefix = prefix(), .name = "recorded_drive", .timed = true });
    REQUIRE(reply.status == wh::request_status::ok);
    const run_summary summary = *executor_->summary();
    const run_route expected = make_run_route(avis::tests::synthetic_drive(), summary.frame, 0);
    CHECK(reply.points.size() == expected.route.points.size());
    CHECK(reply.length == expected.length_m);
    REQUIRE(reply.poses.has_value());
    REQUIRE(reply.poses->size() == expected.route.timed.size());
    const std::int64_t start_ns = avis::tests::synthetic_manifest().main_drive().window.start_ns;
    for (std::size_t i = 0; i < reply.poses->size(); ++i)
    {
        CHECK((*reply.poses)[i].time_ns == expected.route.timed[i].time_ns - start_ns);
        CHECK((*reply.poses)[i].pose.position == expected.route.timed[i].pose.translation);
    }
    const auto unknown = ask<wh::route_reply>("route", wh::route_request{ .prefix = prefix(), .name = "nowhere" });
    CHECK(unknown.status == wh::request_status::not_found);
}

// ---- The privilege gate

TEST_CASE_METHOD(requests_fixture, "world_geometry is marked once per step, when it hands out tiles", "[world][unit]")
{
    const Eigen::Vector3d far_away{ 50'000.0, 0.0, 0.0 };
    Eigen::Vector3d spawn = Eigen::Vector3d::Zero();
    const auto geometry = [&](const Eigen::Vector3d& centre, const std::uint64_t k, const std::uint32_t index)
    {
        return ask<wh::world_geometry_reply>(
            "world_geometry",
            wh::world_geometry_request{ .prefix = prefix(k, index), .region = around(centre, 20.0F) });
    };
    on_phase_ = [&](std::size_t, const wh::host_phase phase, const std::uint64_t k)
    {
        if (phase != wh::host_phase::advance || k == 0)
        {
            return;
        }
        if (k == 1)
        {
            CHECK_FALSE(geometry(spawn, k, 0).tiles.empty());
            CHECK_FALSE(geometry(spawn, k, 1).tiles.empty());
        }
        else if (k == 2)
        {
            CHECK(geometry(far_away, k, 0).tiles.empty());
        }
    };
    start();
    spawn = executor_->summary()->hosts[0].initial_state.pose.position;
    // While loading: marked in step 0
    CHECK(geometry(spawn, 0, 0).status == wh::request_status::ok);
    const std::array<std::size_t, 3> expected{ 1, 1, 0 };
    for (std::uint64_t k = 0; k < expected.size(); ++k)
    {
        CAPTURE(k);
        sink_.clear();
        REQUIRE(step(k).status == control::step_status::ok);
        const auto marked = events();
        CHECK(uses(marked, "world_geometry") == expected[k]);
        for (const auto& event : marked)
        {
            CHECK(event.host_id == "host-a");
            CHECK(event.entity == vehicle_entity(0));
        }
    }
}

TEST_CASE_METHOD(requests_fixture, "A switched-off privileged request is refused", "[world][unit]")
{
    start({ { .privileged = { .world_geometry = false, .ideal_objects = false } } });
    REQUIRE(step(0).status == control::step_status::ok);
    sink_.clear();
    on_phase_ = [&](std::size_t, const wh::host_phase phase, const std::uint64_t k)
    {
        if (phase != wh::host_phase::observe)
        {
            return;
        }
        const auto objects =
            ask<wh::ideal_objects_reply>("ideal_objects", wh::ideal_objects_request{ .prefix = prefix(k) });
        CHECK(objects.status == wh::request_status::refused);
        REQUIRE(objects.diagnostics.size() == 1);
        CHECK_THAT(objects.diagnostics[0].message, ContainsSubstring("switches ideal_objects off"));
        const auto geometry = ask<wh::world_geometry_reply>(
            "world_geometry",
            wh::world_geometry_request{ .prefix = prefix(k, 1), .region = around({ 0, 0, 0 }, 1'000.0F) });
        CHECK(geometry.status == wh::request_status::refused);
        CHECK(geometry.tiles.empty());
    };
    REQUIRE(step(1).status == control::step_status::ok);
    CHECK(events().empty());
    CHECK(
        std::ranges::none_of(
            sink_.messages(), [](const auto& message) { return message.destination.starts_with("objects/"); }));
}

// ---- tile and asset

TEST_CASE_METHOD(requests_fixture, "asset gives the stored files, with and without a run", "[world][unit]")
{
    start();
    auto pack = world_asset::world_asset_pack::open(avis::tests::synthetic_directory());
    REQUIRE(pack.has_value());
    const bool loaded = GENERATE(true, false);
    CAPTURE(loaded);
    if (!loaded)
    {
        executor_->unload();
        REQUIRE(executor_->view() == nullptr);
    }
    for (std::size_t i = 0; i < pack->index().size(); ++i)
    {
        const world_asset::tile_entry entry = pack->index().at(i);
        const auto key = keys::world_asset_tile("world-0", entry.tile.value(), entry.lod, entry.gltf_hash);
        REQUIRE(key.has_value());
        CAPTURE(*key);
        const auto frame = ask("asset", *key);
        REQUIRE(frame.has_value());
        const auto file = network::decode_message<control::asset_reply>(frame->span());
        REQUIRE(file.has_value());
        CHECK(file->second.contents == file_bytes(pack->tile_path(entry)));
        // Its payload, whatever the LOD
        const auto tile_key =
            world_asset::tile_payload_key("world-0", entry.tile, entry.lod, entry.gltf_hash, keys::tile_filter::all);
        const auto payload = ask("tile", *tile_key);
        REQUIRE(payload.has_value());
        CHECK(network::decode_message<wh::tile_payload>(payload->span()).has_value());
    }

    const world_asset::tile_entry first = pack->index().at(0);
    CHECK_FALSE(ask("asset", *keys::world_asset_tile("world-0", first.tile.value(), first.lod, first.gltf_hash + 1))
                    .has_value());
    CHECK_FALSE(ask("asset", *keys::world_asset_texture("world-0", 12345)).has_value());
    CHECK_FALSE(
        ask("tile", *keys::world_tile("world-0", first.tile.value(), 3, first.gltf_hash, keys::tile_filter::all))
            .has_value());
    CHECK_FALSE(ask("tile", "avis/world/world-0/tile/nonsense").has_value());
}

TEST_CASE_METHOD(requests_fixture, "asset gives a pack's texture, if its bytes are the hash's", "[world][unit]")
{
    class no_run final : public run_access
    {
    public:
        std::shared_ptr<const run_view> view() const override
        {
            return nullptr;
        }

        std::shared_ptr<const composed_state> latest_state() const override
        {
            return nullptr;
        }

        void capture(wh::capture_request, capture_completion) override {}
    };

    // The synthetic world has no textures: a copy of it with two, one of them not its hash's
    const std::filesystem::path copy = directory_.path() / "synthetic";
    std::filesystem::copy(avis::tests::synthetic_directory(), copy, std::filesystem::copy_options::recursive);
    auto pack = world_asset::world_asset_pack::open(copy);
    REQUIRE(pack.has_value());
    const std::string text = "not really a texture";
    const auto contents = std::as_bytes(std::span{ text });
    const std::uint64_t hash = world_asset::manifest_hash(contents);
    std::filesystem::create_directories(pack->texture_path(hash).parent_path());
    for (const std::uint64_t named : { hash, hash + 1 })
    {
        std::ofstream{ pack->texture_path(named), std::ios::binary } << text;
    }

    const no_run run;
    const offered_packs packs{ run,
                               { { .world_id = "gone", .directory = directory_.path() / "gone" },
                                 { .world_id = "synthetic", .directory = copy } } };
    asset_handler handler{ packs };
    const std::string key = *keys::world_asset_texture("world-0", hash);
    const auto frame = handler.answer({ .key = key });
    REQUIRE(frame.has_value());
    const auto file = network::decode_message<control::asset_reply>(frame->span());
    REQUIRE(file.has_value());
    CHECK(std::ranges::equal(file->second.contents, contents));

    const std::string corrupt = *keys::world_asset_texture("world-0", hash + 1);
    const auto refused = handler.answer({ .key = corrupt });
    REQUIRE_FALSE(refused.has_value());
    CHECK_THAT(refused.error().message, ContainsSubstring("another hash"));
    const std::string unknown = *keys::world_asset_texture("world-0", hash + 2);
    CHECK_FALSE(handler.answer({ .key = unknown }).has_value());
}

// ---- The request threads

TEST_CASE_METHOD(requests_fixture, "Requests run in parallel, and those of a lane in order", "[world][unit]")
{
    auto dispatcher = request_dispatcher::start(avis::runtime::thread_pool(), 2);
    REQUIRE(dispatcher.has_value());

    // Two at once: each waits for the other
    scripted_handler parallel;
    std::mutex mutex;
    std::condition_variable arrived;
    int waiting = 0;
    parallel.on_request = [&](const wh::world_info_request&)
    {
        std::unique_lock lock{ mutex };
        ++waiting;
        arrived.notify_all();
        arrived.wait_for(lock, std::chrono::seconds{ 10 }, [&] { return waiting >= 2; });
    };
    std::array<std::promise<bool>, 2> answered;
    for (std::uint32_t i = 0; i < 2; ++i)
    {
        (*dispatcher)
            ->submit(
                parallel,
                { .key = "a", .payload = framed_request(i).span() },
                [&answered, i](result<network::message_buffer> reply) { answered[i].set_value(reply.has_value()); });
    }
    CHECK(answered[0].get_future().get());
    CHECK(answered[1].get_future().get());
    CHECK(waiting == 2);

    // A lane: one at a time, the lowest index waiting first
    scripted_handler laned;
    laned.laned = true;
    std::vector<std::uint32_t> order;
    std::atomic<int> running = 0;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    laned.on_request = [&](const wh::world_info_request& request)
    {
        CHECK(++running == 1);
        if (request.prefix.request_index == 7)
        {
            released.wait();
        }
        {
            const std::scoped_lock lock{ mutex };
            order.push_back(request.prefix.request_index);
        }
        --running;
    };
    std::vector<std::promise<void>> done(5);
    const std::array<std::uint32_t, 5> indices{ 7, 9, 3, 8, 1 };
    for (std::size_t i = 0; i < indices.size(); ++i)
    {
        (*dispatcher)
            ->submit(
                laned,
                { .key = "b", .payload = framed_request(indices[i]).span() },
                [&done, i](const result<network::message_buffer>&) { done[i].set_value(); });
        if (i == 0)
        {
            REQUIRE(avis::tests::wait_for([&] { return running == 1; }));
        }
    }
    release.set_value();
    for (auto& promise : done)
    {
        promise.get_future().get();
    }
    CHECK(order == std::vector<std::uint32_t>{ 7, 1, 3, 8, 9 });
}

TEST_CASE_METHOD(
    requests_fixture, "An exception in a handler is internal_error, and the next step runs", "[world][unit]")
{
    start();
    auto dispatcher = request_dispatcher::start(avis::runtime::thread_pool(), 2);
    REQUIRE(dispatcher.has_value());
    scripted_handler throwing;
    throwing.on_request = [](const wh::world_info_request&) { throw std::runtime_error{ "out of luck" }; };
    for (std::uint64_t k = 0; k < 3; ++k)
    {
        std::promise<wh::world_info_reply> replied;
        (*dispatcher)
            ->submit(
                throwing,
                { .key = "a", .payload = framed_request(0).span() },
                [&](const result<network::message_buffer>& frame)
                { replied.set_value(network::decode_message<wh::world_info_reply>(frame.value().span())->second); });
        const wh::world_info_reply reply = replied.get_future().get();
        CHECK(reply.status == wh::request_status::failed);
        REQUIRE(reply.diagnostics.size() == 1);
        CHECK(reply.diagnostics[0].message == "internal_error: out of luck");
        CHECK(step(k).status == control::step_status::ok);
    }

    // A frame that doesn't decode
    const auto garbage = ask("world_info", {}, std::as_bytes(std::span{ "nonsense" }));
    REQUIRE(garbage.has_value());
    CHECK(
        network::decode_message<wh::world_info_reply>(garbage->span())->second.status ==
        wh::request_status::invalid_request);
}

// ---- capture

namespace
{
    class capture_fixture : public requests_fixture
    {
    protected:
        void start_with_lidars()
        {
            std::vector<avis::tests::recorded_sweep> sweeps;
            const world_asset::manifest manifest = avis::tests::synthetic_manifest();
            for (int i = 0; i < 20; ++i)
            {
                dataset::lidar_sweep sweep;
                for (int p = 0; p < 1'000; ++p)
                {
                    sweep.positions.emplace_back(3.0F + 0.01F * static_cast<float>(p), 0.0F, -1.8F);
                }
                sweeps.push_back({ manifest.main_drive().window.start_ns + i * 100'000'000LL, std::move(sweep) });
            }
            avis::tests::write_recording(directory_.path(), manifest.main_drive().recording_id, { "roof" }, sweeps);
            REQUIRE(sensors::add_built_in_models(models_, {}, { directory_.path() }).has_value());
            REQUIRE(models_.add(counting_lidar()).has_value());
            wiring_.captures = [this](const wired_run& run) -> std::unique_ptr<capture_stage>
            { return std::make_unique<sensors::sensor_capturer>(models_, *store_, run, nullptr); };
            start({ { .spawn = "recorded_start" } });
        }

        // At the recorded lidar of step k
        wh::capture_request request(const std::uint64_t k = 0) const
        {
            const run_summary summary = *executor_->summary();
            const run_route drive = make_run_route(avis::tests::synthetic_drive(), summary.frame, 0);
            const auto vehicle = world_asset::pose_at(
                drive.route.timed,
                avis::tests::synthetic_manifest().main_drive().window.start_ns +
                    static_cast<std::int64_t>(k) * avis::tests::synthetic_step_ns);
            REQUIRE(vehicle.has_value());
            wh::capture_request request{ .kind = wh::sensor_kind::lidar,
                                         .model = "counting_lidar",
                                         .kind_parameters = wh::lidar_kind_parameters{},
                                         .recorded_frame = true };
            request.world_pose.position = vehicle->apply({ 0.0, 0.0, 1.8 });
            request.world_pose.orientation = vehicle->rotation.cast<float>().normalized();
            return request;
        }
    };
} // namespace

TEST_CASE_METHOD(capture_fixture, "A capture gives its sample and the recorded frame", "[world][unit]")
{
    start_with_lidars();
    const auto early = ask<wh::capture_reply>("capture", request());
    CHECK(early.status == wh::request_status::failed);
    REQUIRE(step(0).status == control::step_status::ok);

    const auto reply = ask<wh::capture_reply>("capture", request());
    for (const auto& diagnostic : reply.diagnostics)
    {
        UNSCOPED_INFO(diagnostic.path << ": " << diagnostic.message);
    }
    REQUIRE(reply.status == wh::request_status::ok);
    CHECK(reply.header.model == "counting_lidar");
    CHECK(reply.header.step_index == 0);
    CHECK(reply.header.sensor_pose.position == request().world_pose.position);
    REQUIRE(reply.recorded_key.has_value());
    CHECK(
        reply.sample_key == std::format("avis/{}/world/world-0/capture/{}/sample", requests_session, reply.capture_id));

    const auto sample = ask("capture payload", reply.sample_key);
    REQUIRE(sample.has_value());
    const auto points = network::decode_message<wh::lidar_points>(sample->span());
    REQUIRE(points.has_value());
    CHECK(points->second.point_count == 4 + 100); // the world's tiles and the vehicle
    CHECK(points->second.header.model == "counting_lidar");

    const auto recorded = ask("capture payload", *reply.recorded_key);
    REQUIRE(recorded.has_value());
    const auto sweep = network::decode_message<wh::lidar_points>(recorded->span());
    REQUIRE(sweep.has_value());
    CHECK(sweep->second.point_count == 1'000);
    CHECK(sweep->second.header.model == "recorded_frames");
    INFO(sweep->second.header.status_message);
    CHECK(sweep->second.header.status == wh::sample_status::ok);
    CHECK((sweep->second.header.sensor_pose.position - request().world_pose.position).norm() < 1e-3);

    // Off the recorded pose: still there, and says so. The first capture is gone.
    wh::capture_request away = request();
    away.world_pose.position.x() += 5.0;
    const auto second = ask<wh::capture_reply>("capture", away);
    REQUIRE(second.status == wh::request_status::ok);
    CHECK(second.capture_id != reply.capture_id);
    CHECK_FALSE(ask("capture payload", reply.sample_key).has_value());
    const auto degraded = ask("capture payload", *second.recorded_key);
    REQUIRE(degraded.has_value());
    CHECK(
        network::decode_message<wh::lidar_points>(degraded->span())->second.header.status ==
        wh::sample_status::degraded);

    // Without it, no recorded payload
    wh::capture_request plain = request();
    plain.recorded_frame = false;
    const auto third = ask<wh::capture_reply>("capture", plain);
    REQUIRE(third.status == wh::request_status::ok);
    CHECK_FALSE(third.recorded_key.has_value());

    // Kept until the run ends; the steps go on as if there had been none
    REQUIRE(step(1).status == control::step_status::ok);
    CHECK(ask("capture payload", third.sample_key).has_value());
    const auto next = ask<wh::capture_reply>("capture", request(1));
    CHECK(next.header.step_index == 1);
    executor_->unload();
    CHECK_FALSE(ask("capture payload", next.sample_key).has_value());
    CHECK(ask<wh::capture_reply>("capture", away).status == wh::request_status::invalid_request);
}

TEST_CASE_METHOD(capture_fixture, "A capture is checked like a subscription", "[world][unit]")
{
    start_with_lidars();
    REQUIRE(step(0).status == control::step_status::ok);
    const auto refused = [&](const auto& change, const std::string_view path)
    {
        wh::capture_request changed = request();
        change(changed);
        const auto reply = ask<wh::capture_reply>("capture", changed);
        CHECK(reply.status == wh::request_status::invalid_request);
        REQUIRE_FALSE(reply.diagnostics.empty());
        CHECK(reply.diagnostics[0].path == path);
        CHECK(reply.capture_id.empty());
    };
    refused([](wh::capture_request& r) { r.model = "nothing"; }, "model");
    refused([](wh::capture_request& r) { r.model = "ideal_gnss_imu"; }, "kind");
    refused([](wh::capture_request& r) { r.model = "recorded_frames"; }, "pose_binding");
    refused([](wh::capture_request& r) { r.parameters = "range: 0.0\n"; }, "parameters.range");
    refused([](wh::capture_request& r) { r.world_pose.orientation.coeffs().setZero(); }, "world_pose");
}

TEST_CASE("A capture sees every group", "[world][unit]")
{
    composed_state state;
    for (std::uint16_t i = 0; i < 3; ++i)
    {
        state.vehicles.push_back({ .group = { i } });
    }
    const sensors::ray_visibility visible = sensors::visible_from(state, state.vehicles.size(), false);
    CHECK(visible.mask == 0b0000'1111);
    CHECK(visible.own_host == sensors::no_host);
    CHECK(visible.group == visibility_group::every_index);
}

TEST_CASE("The sensor check finds holes and distances", "[world][unit]")
{
    // A 10 m × 10 m floor 2 m under the sensor
    std::vector<geometry::bvh_instance> instances;
    instances.push_back(
        { .kind = geometry::instance_kind::entity,
          .entity = 7,
          .mesh = box_mesh({ 10.0F, 10.0F, 1.0F }, { 0.0F, 0.0F, -2.5F }) });
    const auto bvh = geometry::two_level_bvh::build(std::move(instances));
    wh::lidar_points points;
    points.encoding = wh::lidar_encoding::float32;
    points.positions = { { 0.0F, 0.0F, -2.1F }, { 1.0F, 0.0F, -2.0F }, { 20.0F, 0.0F, -2.0F }, { 0.0F, 0.0F, 0.0F } };
    points.point_count = 4;
    const sensors::mesh_check check = sensors::check_against_mesh(points, {}, bvh);
    CHECK(check.rays == 3); // not the point at the sensor
    CHECK(check.missing == 1);
    CHECK_THAT(check.missing_rate(), WithinAbs(1.0 / 3.0, 1e-12));
    CHECK_THAT(check.mean_distance_m, WithinAbs(0.05, 1e-5)); // 10 cm and 0

    wh::lidar_points quantized;
    quantized.encoding = wh::lidar_encoding::quantized16;
    quantized.scale = 0.01F;
    quantized.quantized_positions = { { 0, 0, -210 } };
    quantized.point_count = 1;
    CHECK_THAT(sensors::check_against_mesh(quantized, {}, bvh).mean_distance_m, WithinAbs(0.1, 1e-5));
}

namespace
{
    class gpu_capture_fixture : public requests_fixture
    {
    protected:
        // After the device; before it goes
        ~gpu_capture_fixture()
        {
            requests_.reset();
            executor_.reset();
        }

        avis::tests::gpu_sensors gpu_;
    };
} // namespace

TEST_CASE_METHOD(
    gpu_capture_fixture, "A raycast_mesh capture sees the world anywhere, between the steps", "[world][gpu]")
{
    REQUIRE(sensors::add_built_in_models(models_, gpu_.raycast_mesh(), {}).has_value());
    wiring_.captures = [this](const wired_run& run) -> std::unique_ptr<capture_stage>
    {
        return std::make_unique<sensors::sensor_capturer>(
            models_, *store_, run, std::shared_ptr<sensors::sensor_gpu>{ gpu_.scene(run) });
    };
    start();
    REQUIRE(step(0).status == control::step_status::ok);
    wh::capture_request request{ .kind = wh::sensor_kind::lidar,
                                 .model = "raycast_mesh",
                                 .kind_parameters = wh::lidar_kind_parameters{} };
    request.world_pose = executor_->summary()->hosts[0].initial_state.pose;
    request.world_pose.position += Eigen::Vector3d{ 6.0, 0.0, 1.8 };
    request.recorded_frame = true; // there are no recordings: a warning
    const auto reply = ask<wh::capture_reply>("capture", request);
    for (const auto& diagnostic : reply.diagnostics)
    {
        UNSCOPED_INFO(diagnostic.path << ": " << diagnostic.message);
    }
    REQUIRE(reply.status == wh::request_status::ok);
    CHECK_FALSE(reply.recorded_key.has_value());
    REQUIRE_FALSE(reply.diagnostics.empty());
    CHECK(reply.diagnostics.back().path == "recorded_frame");
    const auto frame = ask("capture payload", reply.sample_key);
    REQUIRE(frame.has_value());
    const auto points = network::decode_message<wh::lidar_points>(frame->span());
    REQUIRE(points.has_value());
    CHECK(points->second.point_count > 100);

    // The same capture again is the same sample, and the steps go on
    const auto again = ask<wh::capture_reply>("capture", request);
    const auto second = ask("capture payload", again.sample_key);
    REQUIRE(second.has_value());
    CHECK(std::ranges::equal(second->span(), frame->span()));
    CHECK(step(1).status == control::step_status::ok);
}

// ---- Over Zenoh

TEST_CASE_METHOD(requests_fixture, "The requests are answered over loopback sessions", "[world]")
{
    const bool shared_memory = GENERATE(false, true);
    CAPTURE(shared_memory);
    open_sessions(
        1,
        1,
        [&](const avis::tests::loopback_role role, std::size_t, network::session_configuration& configuration)
        {
            configuration.shared_memory.enabled = shared_memory && role != avis::tests::loopback_role::workbench;
            configuration.shared_memory.provider_size = std::size_t{ 16 } << 20;
        });
    start();
    auto output = std::make_unique<std::ostringstream>();
    std::ostringstream& recorded = *output;
    record_hashes hashes{ std::move(output) };
    auto server = request_server::create(world(), avis::runtime::thread_pool(), *requests_, 2, &hashes);
    REQUIRE(server.has_value());
    REQUIRE((*server)->bind(requests_session, "world-0").has_value());
    avis::tests::wait_until_declarations_arrive(world(), host());

    const auto query = [&](const std::string& key, network::message_buffer payload = {})
    { return threading::sync_wait_result(host().query(key, std::move(payload), std::chrono::milliseconds{ 10'000 })); };
    const auto rpc = [&](const keys::world_method method, const auto& request)
    {
        auto frame = network::encode_message(0, request);
        REQUIRE(frame.has_value());
        return query(*keys::session_world_rpc(requests_session, "world-0", method), std::move(*frame));
    };

    const auto info = rpc(keys::world_method::world_info, wh::world_info_request{ prefix() });
    REQUIRE(info.has_value());
    CHECK(network::decode_message<wh::world_info_reply>(info->span())->second.extent.size() == 4);

    const auto geometry =
        rpc(keys::world_method::world_geometry,
            wh::world_geometry_request{ .prefix = prefix(), .region = around({ 0, 0, 0 }, 5'000.0F) });
    REQUIRE(geometry.has_value());
    const auto handles = network::decode_message<wh::world_geometry_reply>(geometry->span());
    REQUIRE(handles.has_value());
    REQUIRE(handles->second.tiles.size() == 4);
    // The replies to the hosts' requests are recorded
    hashes.step({}, {}, { .step_index = 0 });
    CHECK(recorded.str().contains("	request	host-a/world_info	0	"));
    CHECK(recorded.str().contains("	request	host-a/world_geometry	0	"));
    for (const wh::tile_handle& handle : handles->second.tiles)
    {
        const auto fetched = query(handle.key);
        REQUIRE(fetched.has_value());
        const auto direct = ask("tile", handle.key);
        REQUIRE(direct.has_value());
        CHECK(std::ranges::equal(fetched->span(), direct->span()));
    }
    auto pack = world_asset::world_asset_pack::open(avis::tests::synthetic_directory());
    const world_asset::tile_entry entry = pack->index().at(0);
    const std::string asset_key = *keys::world_asset_tile("world-0", entry.tile.value(), entry.lod, entry.gltf_hash);
    const auto asset = query(asset_key);
    REQUIRE(asset.has_value());
    CHECK(
        network::decode_message<control::asset_reply>(asset->span())->second.contents ==
        file_bytes(pack->tile_path(entry)));
    // What isn't there is an error reply, not a timeout
    CHECK_FALSE(query(*keys::world_asset_texture("world-0", 1)).has_value());

    // Unbound: the session's requests are gone, the fetches stay
    (*server)->unbind();
    avis::tests::wait_until_declarations_arrive(world(), host());
    CHECK(query(asset_key).has_value());
    auto frame = network::encode_message(0, wh::world_info_request{ prefix() });
    CHECK_FALSE(
        threading::sync_wait_result(
            host().query(
                *keys::session_world_rpc(requests_session, "world-0", keys::world_method::world_info),
                std::move(*frame),
                std::chrono::milliseconds{ 500 }))
            .has_value());
}
