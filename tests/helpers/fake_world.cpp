#include "helpers/fake_world.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world/asset.h"
#include "avis/network/protocol/world_host/lockstep.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>

namespace avis::tests
{
    namespace
    {
        namespace keys = network::keys;
        namespace protocol = network::protocol;
        namespace world = network::protocol::world;
        namespace wh = network::protocol::world_host;

        using clock = std::chrono::steady_clock;
        using network::incoming_query;
        using network::message_buffer;
        using network::publisher;

        std::int64_t now_ns()
        {
            return steady_now_ns();
        }

        publisher
            declare_publisher(network::session& session, const std::string& key, network::publisher_options options)
        {
            return make_publisher(session, key, options);
        }

        constexpr network::publisher_options stream_options = stream_publisher_options;
        constexpr network::publisher_options status_options = status_publisher_options;

        constexpr std::array world_channels{ keys::world_scene_channel::entity,   keys::world_scene_channel::transform,
                                             keys::world_scene_channel::vehicle,  keys::world_scene_channel::properties,
                                             keys::world_scene_channel::geometry, keys::world_scene_channel::tiles,
                                             keys::world_scene_channel::event };

        constexpr std::array host_channels{ keys::host_scene_channel::entity,
                                            keys::host_scene_channel::transform,
                                            keys::host_scene_channel::properties,
                                            keys::host_scene_channel::geometry,
                                            keys::host_scene_channel::event };

        // What a host is doing as the World sees it: its heartbeats and its session liveliness
        struct host_activity
        {
            std::atomic<std::int64_t> last_heartbeat_ns{ 0 };
            std::atomic<bool> lost{ false };
        };

        struct run_sensor
        {
            std::uint32_t id = 0;
            std::string key;
            wh::sensor_kind kind = wh::sensor_kind::lidar;
            std::string model;
            std::optional<publisher> target;
            std::uint64_t next_sequence = 0;
        };

        struct run_host
        {
            world::load_host load;
            protocol::entity_id vehicle = protocol::no_entity;
            protocol::vehicle_state initial_state;
            bool simulated = false;
            bool registered = false;
            bool subscribed = false;
            wh::privileged_switches privileged;
            std::vector<std::unique_ptr<run_sensor>> sensors;
            std::shared_ptr<host_activity> activity = std::make_shared<host_activity>();
            std::optional<network::subscriber> status_subscriber;
            std::optional<publisher> objects;
            std::map<keys::host_scene_channel, publisher> simulated_scene;
            std::uint64_t simulated_sequence = 0;
        };

        struct world_run
        {
            world::load_request request;
            std::vector<run_host> hosts; // in host-index order; never resized after the load
            std::uint64_t next_step = 0;
            std::optional<network::liveliness_watch> hosts_watch;
        };

        // A frame the step published, kept for a retry
        struct cached_put
        {
            publisher* target = nullptr;
            message_buffer frame;
        };

        std::vector<cached_put> clone_puts(const std::vector<cached_put>& puts)
        {
            std::vector<cached_put> copies;
            copies.reserve(puts.size());
            for (const cached_put& put : puts)
            {
                copies.push_back({ put.target, put.frame.clone() });
            }
            return copies;
        }

        void republish(const std::vector<cached_put>& puts)
        {
            for (const cached_put& put : puts)
            {
                (void)put.target->put(put.frame.clone());
            }
        }

        // One step's execution so far: kept when a host is unresponsive, so a retry resumes it
        struct step_progress
        {
            world::step_request request;
            world_step_script script;
            bool replay = false; // a retry of the last committed step: hosts answer from their caches
            bool actors_done = false;
            std::vector<std::optional<wh::advance_reply>> advances;
            bool samples_done = false;
            std::vector<world::sensor_range> sensor_ranges;
            std::vector<std::optional<wh::observe_reply>> observes;
            bool simulated_done = false;
            std::vector<world::source_range> simulated_sources; // by host index
            std::uint64_t world_first = 0;
            std::vector<cached_put> puts; // guarded by impl::puts_mutex
            protocol::phase_timings timings;
            std::vector<message_buffer> pending_world_frames; // reserved, published after the reply
            std::vector<std::uint64_t> pending_world_channels;
        };
    } // namespace

    struct fake_world::impl
    {
        impl(network::session& session_in, fake_world_options options_in) :
            session{ session_in },
            options{ std::move(options_in) },
            beat{ options.heartbeat_interval, [this] { publish_status(); } }
        {}

        network::session& session;
        const fake_world_options options;

        // ---- Read by the accessors and the heartbeat, any thread

        mutable std::mutex shared_mutex;
        std::map<std::uint64_t, world_step_script> scripts;
        std::function<world_step_script(std::uint64_t)> default_script;
        std::map<std::uint64_t, int> execution_counts;
        int load_count = 0;
        int describe_count = 0;
        std::vector<world_request_record> request_log;
        std::vector<std::string> tile_log;
        std::vector<wh::capture_request> capture_log;
        std::vector<std::string> capture_fetch_log;
        std::map<std::string, wh::lidar_points> capture_payloads; // the last capture's, by key
        std::uint64_t captures_made = 0;
        std::vector<std::string> registrations;
        std::optional<wh::register_vehicle_request> last_registration;
        std::optional<wh::subscribe_request> last_subscription;
        std::map<std::string, std::vector<std::string>> sensor_key_table;

        mutable std::mutex status_mutex;
        protocol::world_state state = protocol::world_state::unbound;
        std::string bound_session_id;
        std::uint64_t status_step = 0;
        protocol::world_phase phase = protocol::world_phase::loading;
        clock::time_point phase_start = clock::now();
        std::vector<protocol::waiting_host> waiting;
        std::uint32_t stream_published = 0;
        std::uint64_t bytes_published = 0;
        publisher* status_target = nullptr;
        std::uint64_t status_sequence = 0;

        std::atomic<bool> stopping{ false };
        std::atomic<std::uint64_t> world_sequence{ 0 };
        std::mutex puts_mutex;

        serial_queue service{ "fake world" };
        heartbeat beat;

        // ---- Owned by the service thread (and, while busy, the parts the executor uses)

        std::optional<network::liveliness_token> presence;
        std::vector<network::queryable> discovery;
        std::vector<network::queryable> assets;

        std::string session_id;
        std::vector<network::queryable> session_queryables;
        std::map<keys::world_scene_channel, publisher> scene;
        std::optional<publisher> status_publisher;
        std::optional<network::liveliness_watch> workbench_watch;

        std::optional<world_run> run;
        std::optional<step_progress> progress; // the step in progress, or the faulted one
        std::optional<world::step_result> last_result;
        std::vector<cached_put> last_puts; // the last finished step's frames, for a cached retry
        bool resumable = false; // faulted on a real host_unresponsive: a retry resumes the step
        protocol::world_state state_before_replay = protocol::world_state::ready;

        bool busy = false; // a load or a step runs on the executor
        bool result_sent = false;
        std::thread executor;
        std::optional<incoming_query> operation_query; // the load or step being executed
        std::vector<incoming_query> held; // retries of the step in progress
        std::vector<incoming_query> unanswered; // subscribe, when the options say so
        std::deque<std::move_only_function<void()>> deferred;

        // ---- Setup

        void start()
        {
            presence.emplace(declare_liveliness(checked_key(keys::world_liveliness(options.world_id))));
            discovery.push_back(declare(
                checked_key(keys::world_rpc(options.world_id, keys::discovery_method::describe)),
                [this](incoming_query query) { on_describe(std::move(query)); }));
            discovery.push_back(declare(
                checked_key(keys::world_rpc(options.world_id, keys::discovery_method::connect)),
                [this](incoming_query query) { on_connect(std::move(query)); }));
            assets.push_back(declare(
                checked_key(keys::all_world_tiles(options.world_id)),
                [this](incoming_query query) { on_tile(std::move(query)); }));
            if (!options.asset_directory.empty())
            {
                for (std::string key : { checked_key(keys::all_world_asset_tiles(options.world_id)),
                                         checked_key(keys::all_world_asset_textures(options.world_id)) })
                {
                    assets.push_back(declare(key, [this](incoming_query query) { on_asset(std::move(query)); }));
                }
            }
        }

        void shut_down()
        {
            stopping.store(true);
            // The executor belongs to the service thread, whose on_step_done or finish_load would join it too: it's
            // taken over there, then joined here
            std::thread running;
            service.run(
                [this, &running]
                {
                    discovery.clear();
                    assets.clear();
                    presence.reset();
                    running = std::move(executor);
                });
            if (running.joinable())
            {
                running.join();
            }
            service.run(
                [this]
                {
                    beat.stop();
                    deferred.clear();
                    held.clear();
                    unanswered.clear();
                    operation_query.reset();
                    unbind();
                });
            service.stop();
            if (executor.joinable())
            {
                executor.join();
            }
        }

        network::liveliness_token declare_liveliness(const std::string& key)
        {
            return make_liveliness(session, key);
        }

        network::queryable declare(const std::string& key, std::function<void(incoming_query)> handle)
        {
            return make_posted_queryable(session, service, key, std::move(handle));
        }

        // ---- Status

        void set_state(const protocol::world_state value)
        {
            const std::scoped_lock lock{ status_mutex };
            state = value;
        }

        protocol::world_state current_state() const
        {
            const std::scoped_lock lock{ status_mutex };
            return state;
        }

        void set_phase(const protocol::world_phase value, std::vector<protocol::waiting_host> waiting_for = {})
        {
            const std::scoped_lock lock{ status_mutex };
            phase = value;
            phase_start = clock::now();
            waiting = std::move(waiting_for);
        }

        void set_waiting(std::vector<protocol::waiting_host> waiting_for)
        {
            const std::scoped_lock lock{ status_mutex };
            waiting = std::move(waiting_for);
        }

        void publish_status()
        {
            const std::scoped_lock lock{ status_mutex };
            if (status_target == nullptr)
            {
                return;
            }
            protocol::world_status status{ .state = state,
                                           .step_index = status_step,
                                           .phase = phase,
                                           .phase_elapsed_ms = milliseconds_since(phase_start),
                                           .waiting_for = waiting,
                                           .stream_published = stream_published,
                                           .bytes_published = bytes_published };
            (void)status_target->put(encode_frame(status_sequence++, status));
        }

        // ---- Discovery and binding (02 §5.2, §5.4)

        void on_describe(incoming_query query)
        {
            world::describe_reply reply = options.catalogue;
            reply.world_id = options.world_id;
            reply.protocol_major = network::workbench_world_protocol.major;
            reply.protocol_minor = network::workbench_world_protocol.minor;
            reply.world_host_api_major = network::world_host_api.major;
            reply.world_host_api_minor = network::world_host_api.minor;
            reply.binding = session_id.empty() ?
                                protocol::binding{} :
                                protocol::binding{ .state = protocol::binding_state::bound, .session_id = session_id };
            {
                const std::scoped_lock lock{ shared_mutex };
                ++describe_count;
            }
            reply_with(query, reply);
        }

        void on_connect(incoming_query query)
        {
            const auto request = decode_frame<world::connect_request>(query.payload());
            if (!request)
            {
                (void)query.reply_error(message_buffer{});
                return;
            }
            world::connect_reply reply{ .status = protocol::connect_status::ok, .id = options.world_id };
            if (request->protocol_major != network::workbench_world_protocol.major)
            {
                reply.status = protocol::connect_status::version_mismatch;
            }
            else if (!session_id.empty() && session_id != request->session_id)
            {
                reply.status = protocol::connect_status::busy;
            }
            else if (session_id.empty())
            {
                bind(request->session_id);
            }
            reply_with(query, reply);
        }

        void bind(const std::string& id)
        {
            session_id = id;
            const auto rpc = [&](const keys::world_method method)
            { return checked_key(keys::session_world_rpc(session_id, options.world_id, method)); };
            const auto add = [&](const keys::world_method method, void (impl::*handler)(incoming_query))
            {
                session_queryables.push_back(declare(
                    rpc(method), [this, handler](incoming_query query) { (this->*handler)(std::move(query)); }));
            };
            add(keys::world_method::disconnect, &impl::on_disconnect);
            add(keys::world_method::load, &impl::on_load);
            add(keys::world_method::step, &impl::on_step);
            add(keys::world_method::unload, &impl::on_unload);
            add(keys::world_method::register_vehicle, &impl::on_register_vehicle);
            add(keys::world_method::subscribe, &impl::on_subscribe);
            add(keys::world_method::world_info, &impl::on_world_info);
            add(keys::world_method::ground, &impl::on_ground);
            add(keys::world_method::route, &impl::on_route);
            add(keys::world_method::world_geometry, &impl::on_world_geometry);
            add(keys::world_method::ideal_objects, &impl::on_ideal_objects);
            add(keys::world_method::capture, &impl::on_capture);
            session_queryables.push_back(declare(
                checked_key(keys::all_capture_payloads(session_id, options.world_id)),
                [this](incoming_query query) { on_capture_payload(std::move(query)); }));

            for (const keys::world_scene_channel channel : world_channels)
            {
                scene.emplace(
                    channel,
                    declare_publisher(
                        session,
                        checked_key(keys::world_scene(session_id, options.world_id, channel)),
                        stream_options));
            }
            status_publisher.emplace(declare_publisher(
                session, checked_key(keys::world_status(session_id, options.world_id)), status_options));

            auto watch = session.watch_liveliness(
                checked_key(keys::workbench_liveliness(session_id)),
                [this](std::string_view, const network::liveliness_event event)
                {
                    if (event == network::liveliness_event::disappeared)
                    {
                        service.post([this] { on_workbench_gone(); });
                    }
                });
            if (!watch)
            {
                throw fake_error{ watch.error().message };
            }
            workbench_watch.emplace(std::move(*watch));

            {
                const std::scoped_lock lock{ status_mutex };
                status_target = &*status_publisher;
                bound_session_id = session_id;
                state = protocol::world_state::connected;
            }
        }

        void unbind()
        {
            drop_run();
            {
                const std::scoped_lock lock{ status_mutex };
                status_target = nullptr;
                bound_session_id.clear();
                state = protocol::world_state::unbound;
            }
            session_queryables.clear();
            scene.clear();
            status_publisher.reset();
            workbench_watch.reset();
            session_id.clear();
        }

        void on_workbench_gone()
        {
            if (session_id.empty())
            {
                return;
            }
            if (busy)
            {
                deferred.push_back([this] { on_workbench_gone(); });
                return;
            }
            unbind();
        }

        void run_deferred()
        {
            while (!busy && !deferred.empty())
            {
                auto work = std::move(deferred.front());
                deferred.pop_front();
                work();
            }
        }

        // Queues query for handler once the load or step finishes; false when not busy
        bool defer_if_busy(incoming_query& query, void (impl::*handler)(incoming_query))
        {
            if (!busy)
            {
                return false;
            }
            deferred.push_back([this, handler, query = std::move(query)]() mutable
                               { (this->*handler)(std::move(query)); });
            return true;
        }

        void on_disconnect(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_disconnect))
            {
                return;
            }
            unbind();
            reply_with(query, world::disconnect_reply{});
        }

        // ---- load, unload (02 §5.5, §5.7)

        void drop_run()
        {
            run.reset();
            progress.reset();
            last_result.reset();
            last_puts.clear();
            resumable = false;
            const std::scoped_lock lock{ shared_mutex };
            execution_counts.clear();
            sensor_key_table.clear();
        }

        void on_unload(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_unload))
            {
                return;
            }
            drop_run();
            set_state(protocol::world_state::connected);
            reply_with(query, world::unload_reply{});
        }

        void on_load(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_load) || stopping.load())
            {
                return;
            }
            auto request = decode_frame<world::load_request>(query.payload());
            if (!request)
            {
                reply_with(
                    query, world::load_reply{ .status = world::load_status::invalid_setup, .message = "garbled" });
                return;
            }
            drop_run();
            world_sequence.store(0);

            world_run loaded{ .request = *request };
            std::map<std::string, std::shared_ptr<host_activity>> activities;
            for (std::size_t index = 0; index < request->hosts.size(); ++index)
            {
                const world::load_host& load = request->hosts[index];
                run_host host{ .load = load,
                               .vehicle = protocol::make_entity_id(protocol::entity_source::world, 0, 100 + index) };
                host.initial_state.pose.position = Eigen::Vector3d{ 20.0 * static_cast<double>(index), 0.0, 0.0 };
                host.initial_state.speed = 5.0;
                host.simulated =
                    std::ranges::find(options.simulated_hosts, load.host_id) != options.simulated_hosts.end();
                host.registered = host.subscribed = host.simulated;
                if (host.simulated)
                {
                    for (const keys::host_scene_channel channel : host_channels)
                    {
                        host.simulated_scene.emplace(
                            channel,
                            declare_publisher(
                                session,
                                checked_key(keys::host_scene(session_id, load.host_id, channel)),
                                stream_options));
                    }
                }
                else
                {
                    auto activity = host.activity;
                    auto subscriber = session.declare_subscriber(
                        checked_key(keys::host_status(session_id, load.host_id)),
                        [activity](network::message_view)
                        {
                            activity->last_heartbeat_ns.store(now_ns());
                            activity->lost.store(false);
                        });
                    if (!subscriber)
                    {
                        throw fake_error{ subscriber.error().message };
                    }
                    host.status_subscriber.emplace(std::move(*subscriber));
                    activities.emplace(checked_key(keys::session_host_liveliness(session_id, load.host_id)), activity);
                }
                host.objects.emplace(declare_publisher(
                    session, checked_key(keys::objects(session_id, options.world_id, load.host_id)), stream_options));
                loaded.hosts.push_back(std::move(host));
            }
            auto watch = session.watch_liveliness(
                checked_key(keys::all_session_host_liveliness(session_id)),
                [activities](const std::string_view key, const network::liveliness_event event)
                {
                    if (const auto found = activities.find(std::string{ key }); found != activities.end())
                    {
                        found->second->lost.store(event == network::liveliness_event::disappeared);
                    }
                });
            if (watch)
            {
                loaded.hosts_watch.emplace(std::move(*watch));
            }
            run.emplace(std::move(loaded));
            {
                const std::scoped_lock lock{ shared_mutex };
                ++load_count;
            }

            operation_query.emplace(std::move(query));
            busy = true;
            set_state(protocol::world_state::loading);
            {
                const std::scoped_lock lock{ status_mutex };
                status_step = 0;
            }
            set_phase(protocol::world_phase::loading);
            beat.start();
            executor = std::thread{ [this]
                                    {
                                        sleep_interruptible(options.load_delay);
                                        service.post([this] { finish_load(); });
                                    } };
        }

        void finish_load()
        {
            if (executor.joinable())
            {
                executor.join();
            }
            busy = false;
            world::load_reply reply;
            if (options.load_failure)
            {
                reply.status = *options.load_failure;
                reply.message = "scripted load failure";
                drop_run();
                set_state(protocol::world_state::connected);
            }
            else
            {
                reply.effective_world_setup = run->request.world_setup;
                reply.step_count = options.step_count;
                for (const run_host& host : run->hosts)
                {
                    reply.hosts.push_back(
                        { .host_id = host.load.host_id,
                          .vehicle_entity = host.vehicle,
                          .initial_state = host.initial_state });
                }
                set_state(protocol::world_state::waiting_for_hosts);
                check_registrations();
            }
            beat.stop();
            reply_with(*operation_query, reply);
            operation_query.reset();
            run_deferred();
        }

        void check_registrations()
        {
            if (!run || current_state() != protocol::world_state::waiting_for_hosts)
            {
                return;
            }
            if (std::ranges::all_of(
                    run->hosts, [](const run_host& host) { return host.registered && host.subscribed; }))
            {
                run->next_step = 0;
                set_state(protocol::world_state::ready);
            }
        }

        run_host* find_host(const std::string& host_id)
        {
            if (!run)
            {
                return nullptr;
            }
            const auto found =
                std::ranges::find(run->hosts, host_id, [](const run_host& host) { return host.load.host_id; });
            return found == run->hosts.end() ? nullptr : &*found;
        }

        // ---- Host registration (02a §3.1)

        void on_register_vehicle(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_register_vehicle))
            {
                return;
            }
            const auto request = decode_frame<wh::register_vehicle_request>(query.payload());
            if (request)
            {
                const std::scoped_lock lock{ shared_mutex };
                registrations.push_back("register_vehicle " + request->host_id);
                last_registration = *request;
            }
            wh::register_vehicle_reply reply{ .status = wh::register_status::not_expected };
            run_host* host = request ? find_host(request->host_id) : nullptr;
            if (request && host != nullptr && !host->simulated &&
                current_state() == protocol::world_state::waiting_for_hosts)
            {
                if (request->world_host_api_major != network::world_host_api.major)
                {
                    reply.status = wh::register_status::version_mismatch;
                }
                else if (options.register_refusal)
                {
                    reply.status = *options.register_refusal;
                }
                else if (request->contact_mesh.empty())
                {
                    reply.status = wh::register_status::invalid_mesh;
                }
                else
                {
                    host->registered = true;
                    host->privileged = request->privileged;
                    reply.status = wh::register_status::ok;
                    reply.vehicle_entity = host->vehicle;
                }
            }
            reply.diagnostics = options.register_diagnostics;
            reply_with(query, reply);
        }

        void on_subscribe(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_subscribe))
            {
                return;
            }
            const auto request = decode_frame<wh::subscribe_request>(query.payload());
            if (request)
            {
                const std::scoped_lock lock{ shared_mutex };
                registrations.push_back("subscribe " + request->host_id);
                last_subscription = *request;
            }
            if (!options.answer_subscribe)
            {
                unanswered.push_back(std::move(query));
                return;
            }
            if (options.subscribe_refusal)
            {
                reply_with(
                    query,
                    wh::subscribe_reply{ .status = wh::subscribe_status::refused,
                                         .diagnostics = *options.subscribe_refusal });
                return;
            }
            run_host* host = request ? find_host(request->host_id) : nullptr;
            if (!request || host == nullptr || !host->registered ||
                current_state() != protocol::world_state::waiting_for_hosts)
            {
                reply_with(
                    query,
                    wh::subscribe_reply{
                        .status = wh::subscribe_status::refused,
                        .diagnostics = { { .severity = protocol::severity::error, .message = "not registering" } } });
                return;
            }
            wh::subscribe_reply reply;
            host->sensors.clear();
            std::vector<std::string> keys_of_host;
            for (std::size_t index = 0; index < request->sensors.size(); ++index)
            {
                const wh::sensor_subscription& subscription = request->sensors[index];
                auto sensor = std::make_unique<run_sensor>();
                sensor->id = static_cast<std::uint32_t>(index);
                sensor->key = checked_key(keys::sensor(session_id, options.world_id, host->load.host_id, sensor->id));
                sensor->kind = subscription.kind;
                sensor->model = subscription.model;
                network::publisher_options sensor_options = stream_options;
                sensor_options.shared_memory = options.sensor_shared_memory;
                sensor->target.emplace(declare_publisher(session, sensor->key, sensor_options));

                wh::subscribed_sensor subscribed{ .name = subscription.name,
                                                  .sensor_id = sensor->id,
                                                  .key = sensor->key,
                                                  .effective_parameters = subscription.parameters };
                if (const auto* camera = std::get_if<wh::camera_kind_parameters>(&subscription.kind_parameters))
                {
                    subscribed.calibration = camera->calibration;
                }
                reply.sensors.push_back(std::move(subscribed));
                keys_of_host.push_back(sensor->key);
                host->sensors.push_back(std::move(sensor));
            }
            host->subscribed = true;
            {
                const std::scoped_lock lock{ shared_mutex };
                sensor_key_table[host->load.host_id] = std::move(keys_of_host);
            }
            reply_with(query, reply);
            check_registrations();
        }

        // ---- World services and privileged requests (02a §6): answered in every state, also while a step runs

        void record_request(const keys::world_method method, const wh::request_prefix& prefix)
        {
            const std::scoped_lock lock{ shared_mutex };
            request_log.push_back({ method, prefix });
        }

        void on_world_info(incoming_query query)
        {
            const auto request = decode_frame<wh::world_info_request>(query.payload());
            if (request)
            {
                record_request(keys::world_method::world_info, request->prefix);
            }
            reply_with(
                query, options.world_info ? options.world_info() : wh::world_info_reply{ .name = options.world_id });
        }

        void on_ground(incoming_query query)
        {
            const auto request = decode_frame<wh::ground_request>(query.payload());
            if (!request)
            {
                reply_with(query, wh::ground_reply{ .status = wh::request_status::invalid_request });
                return;
            }
            record_request(keys::world_method::ground, request->prefix);
            wh::ground_reply reply;
            if (options.ground)
            {
                reply = options.ground(*request);
            }
            else if (const auto* points = std::get_if<wh::ground_points>(&request->query))
            {
                reply.samples.resize(points->points.size(), wh::ground_sample{ .class_id = 1, .drivable = true });
            }
            reply_with(query, reply, request->prefix.step_index);
        }

        void on_route(incoming_query query)
        {
            const auto request = decode_frame<wh::route_request>(query.payload());
            if (!request)
            {
                reply_with(query, wh::route_reply{ .status = wh::request_status::invalid_request });
                return;
            }
            record_request(keys::world_method::route, request->prefix);
            reply_with(
                query,
                options.route ? options.route(*request) : wh::route_reply{ .status = wh::request_status::not_found },
                request->prefix.step_index);
        }

        void on_world_geometry(incoming_query query)
        {
            const auto request = decode_frame<wh::world_geometry_request>(query.payload());
            if (!request)
            {
                reply_with(query, wh::world_geometry_reply{ .status = wh::request_status::invalid_request });
                return;
            }
            record_request(keys::world_method::world_geometry, request->prefix);
            const run_host* host = find_host(request->prefix.host_id);
            wh::world_geometry_reply reply;
            if (host == nullptr)
            {
                reply.status = wh::request_status::not_found;
            }
            else if (!host->privileged.world_geometry)
            {
                reply.status = wh::request_status::refused;
                reply.diagnostics.push_back(
                    { .severity = protocol::severity::error,
                      .message = "world_geometry is switched off for this host" });
            }
            else if (options.world_geometry)
            {
                reply = options.world_geometry(*request);
            }
            reply_with(query, reply, request->prefix.step_index);
        }

        void on_tile(incoming_query query)
        {
            const std::string key{ query.key() };
            {
                const std::scoped_lock lock{ shared_mutex };
                tile_log.push_back(key);
            }
            const auto found = options.tiles.find(key);
            if (found == options.tiles.end())
            {
                (void)query.reply_error(message_buffer{});
                return;
            }
            reply_with(query, found->second);
        }

        // A capture's results replace the last one's (02a §9)
        void on_capture(incoming_query query)
        {
            const auto request = decode_frame<wh::capture_request>(query.payload());
            if (!request)
            {
                reply_with(query, wh::capture_reply{ .status = wh::request_status::invalid_request });
                return;
            }
            wh::capture_reply reply;
            {
                const std::scoped_lock lock{ shared_mutex };
                capture_log.push_back(*request);
                capture_payloads.clear();
                if (!options.capture_points || request->kind != wh::sensor_kind::lidar)
                {
                    reply.status = wh::request_status::refused;
                    reply.diagnostics.push_back(
                        { .severity = protocol::severity::error, .message = "this fake World captures lidars only" });
                }
                else
                {
                    reply.capture_id = std::format("capture-{}", ++captures_made);
                    reply.header = options.capture_points->header;
                    reply.header.kind = wh::sensor_kind::lidar;
                    reply.header.model = request->model;
                    reply.header.step_index = last_result ? last_result->step_index : 0;
                    reply.header.sensor_pose = request->world_pose;
                    reply.sample_key = checked_key(
                        keys::capture_payload(
                            session_id, options.world_id, reply.capture_id, keys::capture_part::sample));
                    wh::lidar_points sample = *options.capture_points;
                    sample.header = reply.header;
                    capture_payloads.emplace(reply.sample_key, std::move(sample));
                    if (request->recorded_frame && options.recorded_points)
                    {
                        reply.recorded_key = checked_key(
                            keys::capture_payload(
                                session_id, options.world_id, reply.capture_id, keys::capture_part::recorded));
                        capture_payloads.emplace(*reply.recorded_key, *options.recorded_points);
                    }
                }
            }
            reply_with(query, reply);
        }

        void on_capture_payload(incoming_query query)
        {
            const std::string key{ query.key() };
            std::optional<wh::lidar_points> payload;
            {
                const std::scoped_lock lock{ shared_mutex };
                capture_fetch_log.push_back(key);
                if (const auto found = capture_payloads.find(key); found != capture_payloads.end())
                {
                    payload = found->second;
                }
            }
            if (!payload)
            {
                (void)query.reply_error(message_buffer{});
                return;
            }
            reply_with(query, *payload);
        }

        void on_ideal_objects(incoming_query query)
        {
            const auto request = decode_frame<wh::ideal_objects_request>(query.payload());
            if (!request)
            {
                reply_with(query, wh::ideal_objects_reply{ .status = wh::request_status::invalid_request });
                return;
            }
            record_request(keys::world_method::ideal_objects, request->prefix);
            run_host* host = find_host(request->prefix.host_id);
            wh::ideal_objects_reply reply{ .step_index = request->prefix.step_index };
            if (host == nullptr)
            {
                reply.status = wh::request_status::not_found;
            }
            else if (!host->privileged.ideal_objects)
            {
                reply.status = wh::request_status::refused;
                reply.diagnostics.push_back(
                    { .severity = protocol::severity::error,
                      .message = "ideal_objects is switched off for this host" });
            }
            else
            {
                if (options.ideal_objects)
                {
                    reply = options.ideal_objects(*request);
                }
                // Every answer is published on objects/{host_id} with the World's stream sequence (02 §7.3)
                const std::uint64_t sequence = world_sequence.fetch_add(1);
                message_buffer frame = encode_frame(sequence, wh::ideal_objects_record{ *request, reply });
                {
                    const std::scoped_lock lock{ puts_mutex };
                    if (progress)
                    {
                        progress->puts.push_back({ &*host->objects, frame.clone() });
                    }
                }
                (void)host->objects->put(std::move(frame));
            }
            reply_with(query, reply, request->prefix.step_index);
        }

        void on_asset(incoming_query query)
        {
            std::uint64_t hash = 0;
            if (auto tile = keys::parse_world_asset_tile(query.key()))
            {
                hash = tile->hash;
            }
            else if (auto texture = keys::parse_world_asset_texture(query.key()))
            {
                hash = texture->hash;
            }
            else
            {
                (void)query.reply_error(message_buffer{});
                return;
            }
            std::ifstream file{ options.asset_directory / std::format("{:016x}", hash), std::ios::binary };
            if (!file)
            {
                (void)query.reply_error(message_buffer{});
                return;
            }
            const std::vector<char> bytes{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
            world::asset_reply reply;
            reply.contents.resize(bytes.size());
            std::ranges::transform(bytes, reply.contents.begin(), [](const char value) { return std::byte(value); });
            reply_with(query, reply);
        }

        // ---- step (02 §5.6, §7.1, §7.2)

        void reply_step(incoming_query& query, const std::uint64_t step, const world::step_status status)
        {
            reply_with(query, world::step_result{ .step_index = step, .status = status }, step);
        }

        world_step_script script_for(const std::uint64_t step)
        {
            const std::scoped_lock lock{ shared_mutex };
            if (const auto found = scripts.find(step); found != scripts.end())
            {
                return found->second;
            }
            return default_script ? default_script(step) : world_step_script{};
        }

        void on_step(incoming_query query)
        {
            const auto request = decode_frame<world::step_request>(query.payload());
            if (!request)
            {
                reply_step(query, 0, world::step_status::data_error);
                return;
            }
            const std::uint64_t step = request->step_index;
            switch (current_state())
            {
            case protocol::world_state::unbound:
            case protocol::world_state::connected:
            case protocol::world_state::loading:
                reply_step(query, step, world::step_status::out_of_order);
                return;
            case protocol::world_state::waiting_for_hosts:
                reply_step(query, step, world::step_status::not_ready);
                return;
            case protocol::world_state::stepping:
                if (progress && step == progress->request.step_index)
                {
                    if (result_sent && last_result)
                    {
                        reply_with(query, *last_result, step);
                    }
                    else
                    {
                        held.push_back(std::move(query)); // a Workbench retry: answered once, with the same result
                    }
                }
                else if (progress && result_sent && step == progress->request.step_index + 1)
                {
                    deferred.push_back([this, query = std::move(query)]() mutable { on_step(std::move(query)); });
                }
                else
                {
                    reply_step(query, step, world::step_status::out_of_order);
                }
                return;
            case protocol::world_state::ready:
                if (step == run->next_step)
                {
                    start_step(std::move(query), *request, false);
                }
                else if (last_result && step == last_result->step_index)
                {
                    start_replay(std::move(query), *request);
                }
                else
                {
                    reply_step(query, step, world::step_status::out_of_order);
                }
                return;
            case protocol::world_state::faulted:
                if (last_result && step == last_result->step_index)
                {
                    if (resumable)
                    {
                        start_step(std::move(query), *request, true);
                    }
                    else
                    {
                        republish(last_puts);
                        reply_with(query, *last_result, step);
                    }
                }
                else
                {
                    reply_step(query, step, world::step_status::out_of_order);
                }
                return;
            case protocol::world_state::ended:
                if (last_result && step == last_result->step_index)
                {
                    start_replay(std::move(query), *request);
                }
                else if (step >= options.step_count)
                {
                    reply_step(query, step, world::step_status::end_of_data);
                }
                else
                {
                    reply_step(query, step, world::step_status::out_of_order);
                }
                return;
            }
        }

        void begin_operation(incoming_query query, const std::uint64_t step)
        {
            if (stopping.load())
            {
                return;
            }
            operation_query.emplace(std::move(query));
            busy = true;
            result_sent = false;
            set_state(protocol::world_state::stepping);
            {
                const std::scoped_lock lock{ status_mutex };
                status_step = step;
                stream_published = 0;
                bytes_published = 0;
            }
            set_phase(protocol::world_phase::actors);
            beat.start();
            executor = std::thread{ [this] { run_executor(); } };
        }

        void start_step(incoming_query query, const world::step_request& request, const bool resume)
        {
            if (!resume)
            {
                const std::size_t hosts = run->hosts.size();
                const std::scoped_lock lock{ puts_mutex };
                progress.emplace();
                progress->request = request;
                progress->script = script_for(request.step_index);
                progress->advances.resize(hosts);
                progress->observes.resize(hosts);
                progress->simulated_sources.resize(hosts);
                progress->world_first = world_sequence.load();
                const std::scoped_lock shared{ shared_mutex };
                ++execution_counts[request.step_index];
            }
            resumable = false;
            begin_operation(std::move(query), request.step_index);
        }

        // A retry of the last committed step: the hosts answer from their caches and re-publish, the World
        // re-publishes its frames, and the cached result is the answer (02 §7.2 rule 2, 02a §3.5)
        void start_replay(incoming_query query, const world::step_request& request)
        {
            state_before_replay = current_state();
            {
                const std::scoped_lock lock{ puts_mutex };
                progress.emplace();
                progress->request = request;
                progress->replay = true;
            }
            begin_operation(std::move(query), request.step_index);
        }

        void run_executor()
        {
            world::step_result result;
            try
            {
                result = progress->replay ? replay_step() : execute_step();
            }
            catch (const std::exception& exception)
            {
                result = world::step_result{ .step_index = progress->request.step_index,
                                             .status = world::step_status::world_fault,
                                             .fault = { .message = exception.what() } };
            }
            const bool publish_later = !progress->pending_world_frames.empty();
            service.post([this, result] { on_step_result(result); });
            if (publish_later)
            {
                publish_world_frames();
            }
            service.post([this] { on_step_done(); });
        }

        void on_step_result(const world::step_result& result)
        {
            last_result = result;
            result_sent = true;
            reply_with(*operation_query, result, result.step_index);
            operation_query.reset();
            for (incoming_query& query : held)
            {
                reply_with(query, result, result.step_index);
            }
            held.clear();
        }

        void on_step_done()
        {
            if (executor.joinable())
            {
                executor.join();
            }
            busy = false;
            const std::uint64_t step = last_result->step_index;
            if (progress->replay)
            {
                progress.reset();
                set_state(state_before_replay);
            }
            else
            {
                std::vector<cached_put> puts;
                {
                    const std::scoped_lock lock{ puts_mutex };
                    puts = clone_puts(progress->puts);
                }
                last_puts = std::move(puts);
                switch (last_result->status)
                {
                case world::step_status::ok:
                    run->next_step = step + 1;
                    progress.reset();
                    set_state(protocol::world_state::ready);
                    break;
                case world::step_status::end_of_data:
                    run->next_step = step + 1;
                    progress.reset();
                    set_state(protocol::world_state::ended);
                    break;
                default:
                    resumable = last_result->status == world::step_status::host_unresponsive &&
                                !progress->script.fault.has_value();
                    if (!resumable)
                    {
                        progress.reset();
                    }
                    set_state(protocol::world_state::faulted);
                    break;
                }
            }
            set_phase(protocol::world_phase::publishing);
            beat.stop();
            run_deferred();
        }

        // ---- The executor's side of a step

        void sleep_interruptible(const std::chrono::milliseconds duration)
        {
            const auto deadline = clock::now() + duration;
            while (!stopping.load() && clock::now() < deadline)
            {
                std::this_thread::sleep_for(
                    std::min<clock::duration>(std::chrono::milliseconds{ 10 }, deadline - clock::now()));
            }
        }

        void add_put(publisher& target, const message_buffer& frame)
        {
            const std::scoped_lock lock{ puts_mutex };
            progress->puts.push_back({ &target, frame.clone() });
        }

        void count_published(const message_buffer& frame)
        {
            const std::scoped_lock lock{ status_mutex };
            ++stream_published;
            bytes_published += frame.size();
        }

        protocol::waiting_host waiting_entry(const run_host& host, const protocol::host_wait_phase phase_waited) const
        {
            const std::int64_t last = host.activity->last_heartbeat_ns.load();
            const std::int64_t age = last == 0 ? 0 : (now_ns() - last) / 1'000'000;
            return { .host_id = host.load.host_id,
                     .phase = phase_waited,
                     .last_heartbeat_age_ms = static_cast<std::uint32_t>(std::max<std::int64_t>(age, 0)),
                     .debug_mode = host.load.debug_mode };
        }

        // Sends one phase to every real host that hasn't answered it, and waits with the inactivity rule. Returns a
        // fault result for the first failing host in host-index order, or nullopt.
        template<typename Reply, typename MakeRequest>
        std::optional<world::step_result> run_phase(
            const keys::host_method method,
            const protocol::host_wait_phase phase_waited,
            std::vector<std::optional<Reply>>& replies,
            MakeRequest make_request)
        {
            const std::uint64_t step = progress->request.step_index;
            struct waiting_query
            {
                std::size_t index;
                std::shared_ptr<pending_reply> pending;
                std::int64_t sent_ns;
            };
            std::vector<waiting_query> queries;
            for (std::size_t index = 0; index < run->hosts.size(); ++index)
            {
                const run_host& host = run->hosts[index];
                if (host.simulated || replies[index])
                {
                    continue;
                }
                const std::string key = checked_key(keys::session_host_rpc(session_id, host.load.host_id, method));
                queries.push_back(
                    { index,
                      pending_reply::start(
                          session, key, encode_frame(step, make_request(index)), options.phase_backstop),
                      now_ns() });
            }

            std::map<std::size_t, world::step_result> failures;
            const auto fail = [&](const std::size_t index, const world::step_status status, std::string message)
            {
                failures.emplace(
                    index,
                    world::step_result{
                        .step_index = step,
                        .status = status,
                        .fault = { .host_id = run->hosts[index].load.host_id, .message = std::move(message) } });
            };

            for (;;)
            {
                std::vector<protocol::waiting_host> waiting_for;
                bool open = false;
                for (waiting_query& query : queries)
                {
                    if (!query.pending || query.pending->done())
                    {
                        continue;
                    }
                    const run_host& host = run->hosts[query.index];
                    const bool debug = host.load.debug_mode != 0;
                    const std::int64_t last = std::max(query.sent_ns, host.activity->last_heartbeat_ns.load());
                    if (stopping.load())
                    {
                        fail(query.index, world::step_status::world_fault, "the fake World is shutting down");
                        query.pending.reset();
                    }
                    else if (!debug && host.activity->lost.load())
                    {
                        fail(query.index, world::step_status::host_lost, "the host's liveliness disappeared");
                        query.pending.reset();
                    }
                    else if (!debug && now_ns() - last > std::chrono::nanoseconds{ options.host_timeout }.count())
                    {
                        fail(query.index, world::step_status::host_unresponsive, "no reply and no host_status");
                        query.pending.reset();
                    }
                    else
                    {
                        open = true;
                        waiting_for.push_back(waiting_entry(host, phase_waited));
                    }
                }
                set_waiting(std::move(waiting_for));
                if (!open)
                {
                    break;
                }
                for (waiting_query& query : queries)
                {
                    if (query.pending && !query.pending->done())
                    {
                        query.pending->wait_for(std::chrono::milliseconds{ 20 });
                        break;
                    }
                }
            }

            for (waiting_query& query : queries)
            {
                if (!query.pending)
                {
                    continue;
                }
                auto outcome = query.pending->take();
                if (!outcome)
                {
                    fail(query.index, world::step_status::host_fault, outcome.error().message);
                    continue;
                }
                auto reply = decode_frame<Reply>(outcome->span());
                if (!reply)
                {
                    fail(query.index, world::step_status::data_error, "a phase reply doesn't decode");
                }
                else if (reply->status == wh::phase_status::host_fault)
                {
                    fail(query.index, world::step_status::host_fault, reply->fault_message);
                }
                else if (reply->status == wh::phase_status::out_of_order)
                {
                    fail(query.index, world::step_status::host_fault, "the host answered out_of_order");
                }
                else
                {
                    replies[query.index] = std::move(*reply);
                }
            }
            if (failures.empty())
            {
                return std::nullopt;
            }
            return failures.begin()->second;
        }

        wh::observe_request observe_request_for(const std::size_t index) const
        {
            const run_host& host = run->hosts[index];
            wh::observe_request request{ .step_index = progress->request.step_index,
                                         .simulation_time_ns = progress->request.simulation_time_ns };
            for (const world::sensor_range& range : progress->sensor_ranges)
            {
                if (range.host_id == host.load.host_id)
                {
                    request.sensor_ranges.push_back(
                        { .sensor_id = range.sensor_id, .first = range.first, .end = range.end });
                }
            }
            return request;
        }

        wh::advance_request advance_request_for() const
        {
            return { .step_index = progress->request.step_index,
                     .simulation_time_ns = progress->request.simulation_time_ns,
                     .delta_time_ns = progress->request.delta_time_ns };
        }

        void publish_samples()
        {
            const std::uint64_t step = progress->request.step_index;
            std::map<std::pair<std::string, std::uint32_t>, std::uint64_t> firsts;
            for (const run_host& host : run->hosts)
            {
                for (const auto& sensor : host.sensors)
                {
                    firsts[{ host.load.host_id, sensor->id }] = sensor->next_sequence;
                }
            }
            for (const scripted_sample& sample : progress->script.samples)
            {
                run_host* host = find_host(sample.host_id);
                if (host == nullptr || sample.sensor_id >= host->sensors.size())
                {
                    throw fake_error{ std::format("no sensor {} of host '{}'", sample.sensor_id, sample.host_id) };
                }
                run_sensor& sensor = *host->sensors[sample.sensor_id];
                wh::lidar_points points = sample.points;
                points.header.sensor_id = sensor.id;
                points.header.kind = wh::sensor_kind::lidar;
                points.header.model = sensor.model;
                points.header.step_index = step;
                points.header.capture_time_ns = progress->request.simulation_time_ns;
                const std::uint64_t sequence = sensor.next_sequence++;

                const auto size = network::encoded_size(points);
                if (!size)
                {
                    throw fake_error{ size.error().message };
                }
                auto buffer = session.allocate(*sensor.target, *size);
                if (!buffer)
                {
                    throw fake_error{ buffer.error().message };
                }
                if (auto encoded = network::encode_message_into(*buffer, sequence, points); !encoded)
                {
                    throw fake_error{ encoded.error().message };
                }
                add_put(*sensor.target, *buffer);
                (void)sensor.target->put(std::move(*buffer));
            }
            for (const run_host& host : run->hosts)
            {
                for (const auto& sensor : host.sensors)
                {
                    progress->sensor_ranges.push_back(
                        { .host_id = host.load.host_id,
                          .sensor_id = sensor->id,
                          .first = firsts[{ host.load.host_id, sensor->id }],
                          .end = sensor->next_sequence });
                }
            }
        }

        void publish_simulated_hosts()
        {
            for (std::size_t index = 0; index < run->hosts.size(); ++index)
            {
                run_host& host = run->hosts[index];
                if (!host.simulated)
                {
                    continue;
                }
                const std::uint64_t first = host.simulated_sequence;
                if (const auto found = progress->script.simulated_host_messages.find(host.load.host_id);
                    found != progress->script.simulated_host_messages.end())
                {
                    for (const host_stream_message& message : found->second)
                    {
                        message_buffer frame = message.encode(host.simulated_sequence++);
                        publisher& target = host.simulated_scene.at(message.channel);
                        add_put(target, frame);
                        (void)target.put(std::move(frame));
                    }
                }
                progress->simulated_sources[index] = { .source = host.load.host_id,
                                                       .stream_first = first,
                                                       .stream_end = host.simulated_sequence };
            }
        }

        // Reserves the World stream's sequences and frames the messages; returns the range's end
        std::uint64_t frame_world_stream()
        {
            for (const world_stream_message& message : progress->script.messages)
            {
                const std::uint64_t sequence = world_sequence.fetch_add(1);
                progress->pending_world_frames.push_back(message.encode(sequence));
                progress->pending_world_channels.push_back(static_cast<std::uint64_t>(message.channel));
            }
            return world_sequence.load();
        }

        void publish_world_frames()
        {
            set_phase(protocol::world_phase::publishing);
            const auto& script = progress->script;
            for (std::size_t index = 0; index < progress->pending_world_frames.size(); ++index)
            {
                if (index > 0 && script.trickle.count() > 0)
                {
                    sleep_interruptible(script.trickle);
                }
                message_buffer& frame = progress->pending_world_frames[index];
                publisher& target =
                    scene.at(static_cast<keys::world_scene_channel>(progress->pending_world_channels[index]));
                add_put(target, frame);
                count_published(frame);
                if (script.drop_message && *script.drop_message == index)
                {
                    continue;
                }
                (void)target.put(std::move(frame));
            }
            progress->pending_world_frames.clear();
            progress->pending_world_channels.clear();
        }

        world::step_result execute_step()
        {
            step_progress& step = *progress;
            const world::step_request& request = step.request;
            const world_step_script& script = step.script;

            const auto actors_start = clock::now();
            if (!step.actors_done)
            {
                std::vector<protocol::waiting_host> waiting_for;
                if (script.waiting_for)
                {
                    if (const run_host* host = find_host(*script.waiting_for))
                    {
                        waiting_for.push_back(waiting_entry(*host, protocol::host_wait_phase::advance));
                    }
                    else
                    {
                        waiting_for.push_back({ .host_id = *script.waiting_for });
                    }
                }
                set_phase(protocol::world_phase::actors, std::move(waiting_for));
                beat.silence(!script.heartbeats);
                sleep_interruptible(script.compute_delay);
                beat.silence(false);
                step.actors_done = true;
                step.timings.push_back({ "actors", microseconds_since(actors_start) });
            }

            const auto advance_start = clock::now();
            set_phase(protocol::world_phase::advance);
            if (auto fault = run_phase<wh::advance_reply>(
                    keys::host_method::advance,
                    protocol::host_wait_phase::advance,
                    step.advances,
                    [&](std::size_t) { return advance_request_for(); }))
            {
                return *fault;
            }
            step.timings.push_back({ "advance wait", microseconds_since(advance_start) });

            set_phase(protocol::world_phase::sensors);
            if (!step.samples_done)
            {
                publish_samples();
                step.samples_done = true;
            }

            const auto observe_start = clock::now();
            set_phase(protocol::world_phase::observe);
            if (!step.simulated_done)
            {
                publish_simulated_hosts();
                step.simulated_done = true;
            }
            if (auto fault = run_phase<wh::observe_reply>(
                    keys::host_method::observe,
                    protocol::host_wait_phase::observe,
                    step.observes,
                    [&](const std::size_t index) { return observe_request_for(index); }))
            {
                return *fault;
            }
            step.timings.push_back({ "observe wait", microseconds_since(observe_start) });

            const std::uint64_t world_end = frame_world_stream();
            if (!script.publish_after_reply)
            {
                publish_world_frames();
            }

            world::step_result result{ .step_index = request.step_index,
                                       .status = request.step_index + 1 == options.step_count ?
                                                     world::step_status::end_of_data :
                                                     world::step_status::ok };
            if (script.fault)
            {
                result.status = *script.fault;
                result.fault = { .host_id = script.fault_host_id, .message = script.fault_message };
            }
            result.sources.push_back({ .source = "", .stream_first = step.world_first, .stream_end = world_end });
            for (std::size_t index = 0; index < run->hosts.size(); ++index)
            {
                const run_host& host = run->hosts[index];
                if (host.simulated)
                {
                    result.sources.push_back(step.simulated_sources[index]);
                }
                else
                {
                    result.sources.push_back(
                        { .source = host.load.host_id,
                          .stream_first = step.observes[index]->stream_first,
                          .stream_end = step.observes[index]->stream_end });
                }
            }
            result.sensor_ranges = step.sensor_ranges;
            result.timings.push_back({ .process = "", .phases = step.timings });
            for (std::size_t index = 0; index < run->hosts.size(); ++index)
            {
                if (run->hosts[index].simulated)
                {
                    continue;
                }
                world::process_timings host_timings{ .process = run->hosts[index].load.host_id };
                host_timings.phases = step.advances[index]->timings;
                std::ranges::copy(step.observes[index]->timings, std::back_inserter(host_timings.phases));
                result.timings.push_back(std::move(host_timings));
            }
            return result;
        }

        world::step_result replay_step()
        {
            std::vector<std::optional<wh::advance_reply>> advances(run->hosts.size());
            std::vector<std::optional<wh::observe_reply>> observes(run->hosts.size());
            // The observe requests carry the cached step's ranges
            progress->sensor_ranges = last_result->sensor_ranges;
            set_phase(protocol::world_phase::advance);
            if (auto fault = run_phase<wh::advance_reply>(
                    keys::host_method::advance,
                    protocol::host_wait_phase::advance,
                    advances,
                    [&](std::size_t) { return advance_request_for(); }))
            {
                return *fault;
            }
            set_phase(protocol::world_phase::observe);
            if (auto fault = run_phase<wh::observe_reply>(
                    keys::host_method::observe,
                    protocol::host_wait_phase::observe,
                    observes,
                    [&](const std::size_t index) { return observe_request_for(index); }))
            {
                return *fault;
            }
            set_phase(protocol::world_phase::publishing);
            republish(last_puts);
            return *last_result;
        }
    };

    fake_world::fake_world(network::session& session, fake_world_options options) :
        impl_{ std::make_unique<impl>(session, std::move(options)) }
    {
        impl_->service.run([this] { impl_->start(); });
    }

    fake_world::~fake_world()
    {
        impl_->shut_down();
    }

    void fake_world::script_step(const std::uint64_t step, world_step_script script)
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        impl_->scripts[step] = std::move(script);
    }

    void fake_world::set_default_script(std::function<world_step_script(std::uint64_t step)> script)
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        impl_->default_script = std::move(script);
    }

    network::protocol::world_state fake_world::state() const
    {
        return impl_->current_state();
    }

    std::string fake_world::bound_session() const
    {
        const std::scoped_lock lock{ impl_->status_mutex };
        return impl_->bound_session_id;
    }

    int fake_world::executions(const std::uint64_t step) const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        const auto found = impl_->execution_counts.find(step);
        return found == impl_->execution_counts.end() ? 0 : found->second;
    }

    int fake_world::loads() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->load_count;
    }

    int fake_world::describes() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->describe_count;
    }

    std::vector<world_request_record> fake_world::requests() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->request_log;
    }

    std::vector<std::string> fake_world::tile_fetches() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->tile_log;
    }

    std::vector<network::protocol::world_host::capture_request> fake_world::captures() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->capture_log;
    }

    std::vector<std::string> fake_world::capture_fetches() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->capture_fetch_log;
    }

    std::vector<std::string> fake_world::registration_requests() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->registrations;
    }

    std::optional<wh::register_vehicle_request> fake_world::last_registration() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->last_registration;
    }

    std::optional<wh::subscribe_request> fake_world::last_subscription() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->last_subscription;
    }

    std::vector<std::string> fake_world::sensor_keys(const std::string& host_id) const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        const auto found = impl_->sensor_key_table.find(host_id);
        return found == impl_->sensor_key_table.end() ? std::vector<std::string>{} : found->second;
    }
} // namespace avis::tests
