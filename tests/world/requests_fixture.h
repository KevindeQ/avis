#ifndef AVIS_TESTS_WORLD_REQUESTS_FIXTURE_H
#define AVIS_TESTS_WORLD_REQUESTS_FIXTURE_H

// A run on the synthetic world with the World's request handlers on it (docs/tasks/19-world.md §19.14): a step executor
// with fake hosts that creep east at 1 m/s, and every built-in handler, asked directly or from a host's phase.

#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/fake_host_channel.h"
#include "world/recording_scene_sink.h"
#include "world/requests/request_server.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/step_executor.h"
#include "world/synthetic_world.h"
#include "world/world_store.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::tests
{
    inline constexpr std::string_view requests_session = "0123456789abcdef";

    class requests_fixture : public network_fixture
    {
    protected:
        requests_fixture() : network_fixture{ configuration() }
        {
            auto store = world::world_store::create(runtime::io_context(), runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
            cache_ = std::make_unique<scene::asset_cache>(runtime::io_context());
        }

        ~requests_fixture()
        {
            requests_.reset();
            executor_.reset();
            store_.reset();
            cache_.reset();
        }

        struct test_host
        {
            std::string spawn = "start";
            std::string group = "shared";
            network::protocol::world_host::privileged_switches privileged;
        };

        // Loads, registers and subscribes host-a, host-b, …; step 0 is next
        void start(const std::vector<test_host>& hosts = { {} })
        {
            namespace wh = network::protocol::world_host;
            const std::vector<world::world_location> worlds{ { .world_id = "synthetic",
                                                               .directory = synthetic_directory() } };
            auto executor = world::step_executor::create(
                runtime::thread_pool(),
                *store_,
                *store_,
                models_,
                *cache_,
                wiring_,
                { .world_id = "world-0",
                  .worlds = worlds,
                  .gpu_supported = true,
                  .mesh_directory = directory_.path() / "vehicles" });
            REQUIRE(executor.has_value());
            executor_ = std::move(*executor);
            requests_ =
                std::make_unique<world::world_requests>(world::request_dependencies{ .world_id = "world-0",
                                                                                     .run = executor_.get(),
                                                                                     .journal = &executor_->journal(),
                                                                                     .tiles = store_.get(),
                                                                                     .cache = cache_.get(),
                                                                                     .worlds = worlds });

            std::vector<network::protocol::world::load_host> loads;
            for (std::size_t i = 0; i < hosts.size(); ++i)
            {
                loads.push_back(synthetic_host(id(i), static_cast<std::uint8_t>(i), hosts[i].spawn));
                loads.back().visibility_group = hosts[i].group;
            }
            std::promise<network::protocol::world::load_reply> replied;
            executor_->load(
                std::string{ requests_session },
                synthetic_load_request(
                    std::move(loads),
                    synthetic_setup_text("  - { name: recorded_start, on_route: recorded_drive, at: 0m }\n")),
                [&replied](network::protocol::world::load_reply reply) { replied.set_value(std::move(reply)); });
            REQUIRE(replied.get_future().get().status == network::protocol::world::load_status::ok);
            for (std::size_t i = 0; i < hosts.size(); ++i)
            {
                REQUIRE(
                    executor_
                        ->register_vehicle(
                            { .host_id = id(i),
                              .world_host_api_major = network::world_host_api.major,
                              .world_host_api_minor = network::world_host_api.minor,
                              .contact_mesh = car_contact_mesh(),
                              .privileged = hosts[i].privileged })
                        .status == wh::register_status::ok);
                REQUIRE(executor_->subscribe({ .host_id = id(i), .sensors = {} }).status == wh::subscribe_status::ok);
            }
            REQUIRE(executor_->wait_first_active_set().has_value());
            const world::run_summary summary = *executor_->summary();
            wiring_.on_channel = [this, summary](const std::size_t index, fake_host_channel& channel)
            {
                channel.set_drive(
                    [initial = summary.hosts[index].initial_state](const std::uint64_t k, const std::int64_t t_ns)
                    {
                        network::protocol::vehicle_state state = initial;
                        state.simulation_time_ns = t_ns;
                        if (k > 0)
                        {
                            state.pose.position.x() += 1e-9 * static_cast<double>(t_ns);
                            state.linear_velocity = { 1.0, 0.0, 0.0 };
                            state.speed = 1.0;
                        }
                        return state;
                    });
                channel.on_call(
                    [this, index](const network::protocol::world_host::host_phase phase, const std::uint64_t k)
                    {
                        if (on_phase_)
                        {
                            on_phase_(index, phase, k);
                        }
                    });
            };
        }

        static std::string id(const std::size_t host)
        {
            return std::string{ "host-" } + static_cast<char>('a' + host);
        }

        network::protocol::world::step_result step(const std::uint64_t k)
        {
            std::promise<network::protocol::world::step_result> stepped;
            executor_->step(
                { .step_index = k,
                  .simulation_time_ns = static_cast<std::int64_t>(k) * synthetic_step_ns,
                  .delta_time_ns = synthetic_step_ns },
                [&stepped](network::protocol::world::step_result result) { stepped.set_value(std::move(result)); });
            return stepped.get_future().get();
        }

        // The reply's frame of the handler
        result<network::message_buffer>
            ask(const std::string_view handler,
                const std::string_view key,
                const std::span<const std::byte> payload = {}) const
        {
            world::request_handler* found = requests_->find(handler);
            REQUIRE(found != nullptr);
            return found->answer({ .key = key, .payload = payload });
        }

        template<typename Reply, typename Request>
        Reply ask(const std::string_view handler, const Request& request) const
        {
            const auto frame = network::encode_message(0, request);
            REQUIRE(frame.has_value());
            const auto reply = ask(handler, {}, frame->span());
            REQUIRE(reply.has_value());
            auto decoded = network::decode_message<Reply>(reply->span());
            REQUIRE(decoded.has_value());
            return std::move(decoded->second);
        }

        // The timeline events and the objects records on the sink, in order
        std::vector<network::protocol::timeline_event_entry> events() const
        {
            std::vector<network::protocol::timeline_event_entry> entries;
            for (const recorded_message& message : sink_.messages())
            {
                if (message.destination == "scene/event")
                {
                    auto decoded = network::decode_message<network::protocol::timeline_event>(message.bytes);
                    REQUIRE(decoded.has_value());
                    entries.insert(entries.end(), decoded->second.events.begin(), decoded->second.events.end());
                }
            }
            return entries;
        }

        static std::size_t
            uses(const std::vector<network::protocol::timeline_event_entry>& events, const std::string_view name)
        {
            return static_cast<std::size_t>(std::ranges::count_if(
                events,
                [&](const auto& event)
                {
                    return event.kind == network::protocol::timeline_event_kind::privileged_use && event.name == name;
                }));
        }

        temporary_directory directory_;
        world::sensors::sensor_model_registry models_; // filled before start()
        std::unique_ptr<world::world_store> store_;
        std::unique_ptr<scene::asset_cache> cache_;
        recording_scene_sink sink_;
        fake_step_wiring wiring_{ sink_ };
        // On the executor's thread, before a host's phase completes
        std::function<void(std::size_t host, network::protocol::world_host::host_phase phase, std::uint64_t step)>
            on_phase_;
        std::unique_ptr<world::step_executor> executor_;
        std::unique_ptr<world::world_requests> requests_;

    private:
        static runtime_configuration configuration()
        {
            runtime_configuration configuration = small_runtime_configuration();
            // The store's two loaders, the executor, two request threads, and one to spare
            configuration.application_threads = 6;
            return configuration;
        }
    };
} // namespace avis::tests

#endif
