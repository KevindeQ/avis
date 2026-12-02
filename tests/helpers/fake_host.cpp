#include "helpers/fake_host.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <thread>
#include <utility>

namespace avis::tests
{
    namespace
    {
        namespace keys = network::keys;
        namespace protocol = network::protocol;
        namespace host = network::protocol::host;
        namespace wh = network::protocol::world_host;

        using clock = std::chrono::steady_clock;
        using network::incoming_query;
        using network::message_buffer;
        using network::publisher;

        constexpr std::array host_channels{ keys::host_scene_channel::entity,
                                            keys::host_scene_channel::transform,
                                            keys::host_scene_channel::properties,
                                            keys::host_scene_channel::geometry,
                                            keys::host_scene_channel::event };

        struct cached_put
        {
            publisher* target = nullptr;
            message_buffer frame;
        };

        // A phase's answer, kept for a repeat of it (02a §3.5)
        struct phase_cache
        {
            std::uint64_t step = 0;
            message_buffer reply;
            std::vector<cached_put> puts;
        };

        // What a phase run on the executor gives back
        struct phase_outcome
        {
            wh::host_phase phase = wh::host_phase::advance;
            std::uint64_t step = 0;
            bool fault = false;
            message_buffer reply;
            std::vector<cached_put> puts;
        };
    } // namespace

    struct fake_host::impl
    {
        impl(network::session& session_in, fake_host_options options_in) :
            session{ session_in },
            options{ std::move(options_in) },
            beat{ options.heartbeat_interval, [this] { publish_status(); } }
        {}

        network::session& session;
        const fake_host_options options;

        // ---- Read by the accessors, the sample handlers and the heartbeat

        mutable std::mutex shared_mutex;
        std::condition_variable samples_changed;
        std::map<std::uint64_t, host_step_script> scripts;
        std::map<std::pair<std::uint64_t, wh::host_phase>, int> execution_counts;
        int load_count = 0;
        std::vector<host_request_record> request_log;
        std::vector<std::string> layers;
        std::map<std::uint32_t, std::map<std::uint64_t, message_buffer>> received;

        mutable std::mutex status_mutex;
        wh::host_state state = wh::host_state::unbound;
        std::string bound_session_id;
        std::string bound_host_id;
        std::uint64_t status_step = 0;
        wh::host_phase phase = wh::host_phase::loading;
        clock::time_point phase_start = clock::now();
        publisher* status_target = nullptr;
        std::uint64_t status_sequence = 0;

        std::atomic<bool> stopping{ false };
        serial_queue service{ "fake host" };
        heartbeat beat;

        // ---- Owned by the service thread (and, while busy, the parts the executor uses)

        std::optional<network::liveliness_token> presence;
        std::vector<network::queryable> discovery;

        std::string session_id;
        std::string scenario_id; // as_host_id: the id in the session
        std::vector<network::queryable> session_queryables;
        std::optional<network::liveliness_token> session_token;
        std::map<keys::host_scene_channel, publisher> scene;
        std::optional<publisher> status_publisher;
        std::optional<network::liveliness_watch> workbench_watch;

        std::optional<host::load_request> load;
        std::vector<network::subscriber> sample_subscribers;
        std::optional<network::liveliness_watch> world_watch;
        std::uint64_t stream_sequence = 0;
        std::uint64_t next_step = 0;
        std::uint64_t request_step = 0;
        std::uint32_t next_request_index = 0;
        std::optional<phase_cache> last_advance;
        std::optional<phase_cache> last_observe;
        std::optional<phase_outcome> failed; // the faulted phase's answer

        bool busy = false;
        std::thread executor;
        std::optional<incoming_query> operation_query;
        wh::host_phase running_phase = wh::host_phase::loading;
        std::uint64_t running_step = 0;
        std::vector<incoming_query> held;
        std::deque<std::move_only_function<void()>> deferred;

        // ---- Setup

        void start()
        {
            presence.emplace(make_liveliness(session, checked_key(keys::host_liveliness(options.host_id))));
            discovery.push_back(make_posted_queryable(
                session,
                service,
                checked_key(keys::host_rpc(options.host_id, keys::discovery_method::describe)),
                [this](incoming_query query) { on_describe(std::move(query)); }));
            discovery.push_back(make_posted_queryable(
                session,
                service,
                checked_key(keys::host_rpc(options.host_id, keys::discovery_method::connect)),
                [this](incoming_query query) { on_connect(std::move(query)); }));
        }

        void shut_down()
        {
            stopping.store(true);
            // The executor belongs to the service thread, whose finish_load would join it too: it's taken over
            // there, then joined here
            std::thread running;
            service.run(
                [this, &running]
                {
                    discovery.clear();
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
                    operation_query.reset();
                    unbind();
                });
            service.stop();
            if (executor.joinable())
            {
                executor.join();
            }
        }

        // ---- Status (02a §3.4)

        void set_state(const wh::host_state value)
        {
            const std::scoped_lock lock{ status_mutex };
            state = value;
        }

        wh::host_state current_state() const
        {
            const std::scoped_lock lock{ status_mutex };
            return state;
        }

        void set_phase(const wh::host_phase value, const std::uint64_t step)
        {
            const std::scoped_lock lock{ status_mutex };
            phase = value;
            status_step = step;
            phase_start = clock::now();
        }

        void publish_status()
        {
            const std::scoped_lock lock{ status_mutex };
            if (status_target == nullptr)
            {
                return;
            }
            const wh::host_status status{ .state = state,
                                          .step_index = status_step,
                                          .phase = phase,
                                          .phase_elapsed_ms = milliseconds_since(phase_start),
                                          .debug_mode = static_cast<std::uint8_t>(options.debug_mode.enabled ? 1 : 0) };
            (void)status_target->put(encode_frame(status_sequence++, status));
        }

        // ---- Discovery and binding (02 §5.3, §5.4)

        void on_describe(incoming_query query)
        {
            host::describe_reply reply = options.catalogue;
            reply.host_id = options.host_id;
            reply.protocol_major = network::workbench_host_protocol.major;
            reply.protocol_minor = network::workbench_host_protocol.minor;
            reply.world_host_api_major = network::world_host_api.major;
            reply.world_host_api_minor = network::world_host_api.minor;
            reply.binding = session_id.empty() ?
                                protocol::binding{} :
                                protocol::binding{ .state = protocol::binding_state::bound, .session_id = session_id };
            reply.debug_mode = options.debug_mode;
            reply_with(query, reply);
        }

        void on_connect(incoming_query query)
        {
            const auto request = decode_frame<host::connect_request>(query.payload());
            if (!request)
            {
                (void)query.reply_error(message_buffer{});
                return;
            }
            host::connect_reply reply{ .status = protocol::connect_status::ok };
            const std::string as_host_id = request->as_host_id.empty() ? options.host_id : request->as_host_id;
            if (request->protocol_major != network::workbench_host_protocol.major)
            {
                reply.status = protocol::connect_status::version_mismatch;
            }
            else if (!session_id.empty() && (session_id != request->session_id || scenario_id != as_host_id))
            {
                reply.status = protocol::connect_status::busy;
            }
            else if (session_id.empty())
            {
                bind(request->session_id, as_host_id);
            }
            reply.id = reply.status == protocol::connect_status::ok ? scenario_id : options.host_id;
            reply_with(query, reply);
        }

        void bind(const std::string& session, const std::string& as_host_id)
        {
            session_id = session;
            scenario_id = as_host_id;
            const auto add = [&](const keys::host_method method, void (impl::*handler)(incoming_query))
            {
                session_queryables.push_back(make_posted_queryable(
                    this->session,
                    service,
                    checked_key(keys::session_host_rpc(session_id, scenario_id, method)),
                    [this, handler](incoming_query query) { (this->*handler)(std::move(query)); }));
            };
            add(keys::host_method::disconnect, &impl::on_disconnect);
            add(keys::host_method::load, &impl::on_load);
            add(keys::host_method::unload, &impl::on_unload);
            add(keys::host_method::layers, &impl::on_layers);
            add(keys::host_method::advance, &impl::on_advance);
            add(keys::host_method::observe, &impl::on_observe);

            for (const keys::host_scene_channel channel : host_channels)
            {
                scene.emplace(
                    channel,
                    make_publisher(
                        this->session,
                        checked_key(keys::host_scene(session_id, scenario_id, channel)),
                        stream_publisher_options));
            }
            status_publisher.emplace(make_publisher(
                this->session, checked_key(keys::host_status(session_id, scenario_id)), status_publisher_options));
            session_token.emplace(
                make_liveliness(this->session, checked_key(keys::session_host_liveliness(session_id, scenario_id))));
            workbench_watch.emplace(make_liveliness_watch(
                this->session,
                checked_key(keys::workbench_liveliness(session_id)),
                [this](std::string_view, const network::liveliness_event event)
                {
                    if (event == network::liveliness_event::disappeared)
                    {
                        service.post([this] { on_workbench_gone(); });
                    }
                }));

            const std::scoped_lock lock{ status_mutex };
            status_target = &*status_publisher;
            bound_session_id = session_id;
            bound_host_id = scenario_id;
            state = wh::host_state::connected;
        }

        void unbind()
        {
            drop_run();
            {
                const std::scoped_lock lock{ status_mutex };
                status_target = nullptr;
                bound_session_id.clear();
                bound_host_id.clear();
                state = wh::host_state::unbound;
            }
            session_queryables.clear();
            scene.clear();
            status_publisher.reset();
            session_token.reset();
            workbench_watch.reset();
            session_id.clear();
            scenario_id.clear();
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
            reply_with(query, host::disconnect_reply{});
        }

        // ---- load, unload, layers (02 §5.8, §5.9)

        void drop_run()
        {
            world_watch.reset();
            sample_subscribers.clear();
            load.reset();
            last_advance.reset();
            last_observe.reset();
            failed.reset();
            next_step = 0;
            stream_sequence = 0;
            const std::scoped_lock lock{ shared_mutex };
            execution_counts.clear();
            received.clear();
            request_log.clear();
        }

        void on_unload(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_unload))
            {
                return;
            }
            drop_run();
            set_state(wh::host_state::connected);
            reply_with(query, host::unload_reply{});
        }

        void on_world_gone()
        {
            if (busy)
            {
                deferred.push_back([this] { on_world_gone(); });
                return;
            }
            if (load)
            {
                drop_run();
                set_state(wh::host_state::connected);
            }
        }

        // Allowed in every bound state, also while a phase runs; it takes effect from the next step
        void on_layers(incoming_query query)
        {
            const auto request = decode_frame<host::layers_request>(query.payload());
            host::layers_reply reply;
            if (!request)
            {
                reply.status = protocol::reply_status::failed;
            }
            else
            {
                const std::scoped_lock lock{ shared_mutex };
                layers = request->enabled_layers;
                reply.known_layers = layers;
            }
            reply_with(query, reply);
        }

        void on_load(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_load) || stopping.load())
            {
                return;
            }
            auto request = decode_frame<host::load_request>(query.payload());
            if (!request)
            {
                reply_with(query, host::load_reply{ .status = host::load_status::invalid_setup, .message = "garbled" });
                return;
            }
            drop_run();
            load = std::move(*request);
            {
                const std::scoped_lock lock{ shared_mutex };
                ++load_count;
                layers = load->enabled_layers;
            }
            operation_query.emplace(std::move(query));
            busy = true;
            running_phase = wh::host_phase::loading;
            set_state(wh::host_state::loading);
            set_phase(wh::host_phase::loading, 0);
            beat.start();
            executor = std::thread{ [this]
                                    {
                                        host::load_reply reply;
                                        try
                                        {
                                            reply = run_load();
                                        }
                                        catch (const std::exception& exception)
                                        {
                                            reply = { .status = host::load_status::world_refused,
                                                      .message = exception.what() };
                                        }
                                        service.post([this, reply] { finish_load(reply); });
                                    } };
        }

        host::load_reply run_load()
        {
            const auto rpc = [&](const keys::world_method method)
            { return checked_key(keys::session_world_rpc(session_id, load->world_id, method)); };

            const wh::register_vehicle_request registration{ .host_id = scenario_id,
                                                             .world_host_api_major = network::world_host_api.major,
                                                             .world_host_api_minor = network::world_host_api.minor,
                                                             .contact_mesh = load->contact_mesh,
                                                             .display_model = load->display_model,
                                                             .privileged = options.privileged };
            // The World declared its session queryables when the Workbench bound it, on another link than the one
            // this load came by, so they may not have reached this session yet: a query that gets no reply is retried
            // until world_timeout (see the task's open points)
            const auto deadline = clock::now() + options.world_timeout;
            std::optional<wh::register_vehicle_reply> answer;
            while (!answer)
            {
                try
                {
                    answer = call<wh::register_vehicle_reply>(
                        session, rpc(keys::world_method::register_vehicle), registration, options.world_timeout);
                }
                catch (const fake_error&)
                {
                    if (clock::now() >= deadline || stopping.load())
                    {
                        throw;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{ 20 });
                }
            }
            const wh::register_vehicle_reply& registered = *answer;
            if (registered.status != wh::register_status::ok)
            {
                return { .status = host::load_status::world_refused,
                         .message = "register_vehicle was refused",
                         .diagnostics = registered.diagnostics };
            }

            const auto subscribed = call<wh::subscribe_reply>(
                session,
                rpc(keys::world_method::subscribe),
                wh::subscribe_request{ .host_id = scenario_id, .sensors = options.sensors },
                options.world_timeout);
            if (subscribed.status != wh::subscribe_status::ok)
            {
                return { .status = host::load_status::world_refused,
                         .message = "subscribe was refused",
                         .diagnostics = subscribed.diagnostics };
            }

            host::load_reply reply{ .effective_parameters = load->host_setup };
            for (std::size_t index = 0; index < subscribed.sensors.size(); ++index)
            {
                const wh::subscribed_sensor& sensor = subscribed.sensors[index];
                const std::uint32_t id = sensor.sensor_id;
                sample_subscribers.push_back(make_subscriber(
                    session,
                    sensor.key,
                    [this, id](const network::message_view sample)
                    {
                        const auto header = network::decode_header(sample.payload());
                        if (!header)
                        {
                            return;
                        }
                        {
                            const std::scoped_lock lock{ shared_mutex };
                            received[id].insert_or_assign(header->sequence, message_buffer::copy_of(sample));
                        }
                        samples_changed.notify_all();
                    }));
                reply.sensors.push_back(
                    { .name = sensor.name,
                      .sensor_id = id,
                      .key = sensor.key,
                      .kind = options.sensors.at(index).kind,
                      .model = options.sensors.at(index).model,
                      .effective_parameters = sensor.effective_parameters,
                      .calibration = sensor.calibration });
            }
            // A query travels behind the subscribers' declarations on the link to the World, so once world_info
            // answers, the World knows them and step 0's samples reach them
            (void)call<wh::world_info_reply>(
                session,
                rpc(keys::world_method::world_info),
                wh::world_info_request{ .prefix = { .host_id = scenario_id } },
                options.world_timeout);
            if (options.privileged.world_geometry)
            {
                reply.privileged.push_back("world_geometry");
            }
            if (options.privileged.ideal_objects)
            {
                reply.privileged.push_back("ideal_objects");
            }
            return reply;
        }

        void finish_load(const host::load_reply& reply)
        {
            if (executor.joinable())
            {
                executor.join();
            }
            busy = false;
            if (reply.status == host::load_status::ok)
            {
                world_watch.emplace(make_liveliness_watch(
                    session,
                    checked_key(keys::world_liveliness(load->world_id)),
                    [this](std::string_view, const network::liveliness_event event)
                    {
                        if (event == network::liveliness_event::disappeared)
                        {
                            service.post([this] { on_world_gone(); });
                        }
                    }));
                set_state(wh::host_state::ready);
            }
            else
            {
                drop_run();
                set_state(wh::host_state::connected);
            }
            beat.stop();
            reply_with(*operation_query, reply);
            operation_query.reset();
            run_deferred();
        }

        // ---- advance, observe (02a §3.2, §3.3, §3.5)

        host_step_script script_for(const std::uint64_t step)
        {
            const std::scoped_lock lock{ shared_mutex };
            const auto found = scripts.find(step);
            return found == scripts.end() ? host_step_script{} : found->second;
        }

        static void republish(const std::vector<cached_put>& puts)
        {
            for (const cached_put& put : puts)
            {
                (void)put.target->put(put.frame.clone());
            }
        }

        template<typename Reply>
        void reply_out_of_order(incoming_query& query, const std::uint64_t step)
        {
            reply_with(query, Reply{ .step_index = step, .status = wh::phase_status::out_of_order }, step);
        }

        // The answer to a repeat of the faulted or the last answered phase, if it is one
        bool answer_from_cache(
            incoming_query& query,
            const wh::host_phase phase_asked,
            const std::uint64_t step,
            std::optional<phase_cache>& cache)
        {
            if (current_state() == wh::host_state::faulted)
            {
                if (failed && failed->phase == phase_asked && failed->step == step)
                {
                    (void)query.reply(failed->reply.clone());
                    return true;
                }
                return false;
            }
            if (cache && cache->step == step)
            {
                republish(cache->puts);
                (void)query.reply(cache->reply.clone());
                return true;
            }
            return false;
        }

        // A query for the phase in progress is held; any other waits for it to finish
        bool hold_or_defer(
            incoming_query& query,
            const wh::host_phase phase_asked,
            const std::uint64_t step,
            void (impl::*handler)(incoming_query))
        {
            if (!busy)
            {
                return false;
            }
            if (running_phase == phase_asked && running_step == step)
            {
                held.push_back(std::move(query));
            }
            else
            {
                defer_if_busy(query, handler);
            }
            return true;
        }

        void on_advance(incoming_query query)
        {
            const auto request = decode_frame<wh::advance_request>(query.payload());
            if (!request)
            {
                reply_out_of_order<wh::advance_reply>(query, 0);
                return;
            }
            const std::uint64_t step = request->step_index;
            if (hold_or_defer(query, wh::host_phase::advance, step, &impl::on_advance) ||
                answer_from_cache(query, wh::host_phase::advance, step, last_advance))
            {
                return;
            }
            if (current_state() == wh::host_state::ready && step == next_step && !stopping.load())
            {
                start_phase(std::move(query), wh::host_phase::advance, step, request->simulation_time_ns, {});
                return;
            }
            reply_out_of_order<wh::advance_reply>(query, step);
        }

        void on_observe(incoming_query query)
        {
            const auto request = decode_frame<wh::observe_request>(query.payload());
            if (!request)
            {
                reply_out_of_order<wh::observe_reply>(query, 0);
                return;
            }
            const std::uint64_t step = request->step_index;
            if (hold_or_defer(query, wh::host_phase::observe, step, &impl::on_observe) ||
                answer_from_cache(query, wh::host_phase::observe, step, last_observe))
            {
                return;
            }
            if (current_state() == wh::host_state::advanced && last_advance && last_advance->step == step &&
                !stopping.load())
            {
                start_phase(
                    std::move(query),
                    wh::host_phase::observe,
                    step,
                    request->simulation_time_ns,
                    request->sensor_ranges);
                return;
            }
            reply_out_of_order<wh::observe_reply>(query, step);
        }

        void start_phase(
            incoming_query query,
            const wh::host_phase phase_run,
            const std::uint64_t step,
            const std::int64_t time_ns,
            std::vector<wh::sensor_range> ranges)
        {
            if (phase_run == wh::host_phase::advance && step != request_step)
            {
                request_step = step;
                next_request_index = 0;
            }
            {
                const std::scoped_lock lock{ shared_mutex };
                ++execution_counts[{ step, phase_run }];
            }
            operation_query.emplace(std::move(query));
            busy = true;
            running_phase = phase_run;
            running_step = step;
            set_state(phase_run == wh::host_phase::advance ? wh::host_state::advancing : wh::host_state::observing);
            set_phase(phase_run, step);
            beat.start();
            executor = std::thread{ [this, phase_run, step, time_ns, ranges = std::move(ranges)]
                                    {
                                        phase_outcome outcome;
                                        try
                                        {
                                            outcome = phase_run == wh::host_phase::advance ?
                                                          run_advance(step, time_ns) :
                                                          run_observe(step, time_ns, ranges);
                                        }
                                        catch (const std::exception& exception)
                                        {
                                            outcome = fault_outcome(phase_run, step, exception.what());
                                        }
                                        service.post([this, outcome = std::move(outcome)]() mutable
                                                     { finish_phase(std::move(outcome)); });
                                    } };
        }

        static phase_outcome
            fault_outcome(const wh::host_phase phase_run, const std::uint64_t step, const std::string& message)
        {
            phase_outcome outcome{ .phase = phase_run, .step = step, .fault = true };
            if (phase_run == wh::host_phase::advance)
            {
                outcome.reply = encode_frame(
                    step,
                    wh::advance_reply{
                        .step_index = step, .status = wh::phase_status::host_fault, .fault_message = message });
            }
            else
            {
                outcome.reply = encode_frame(
                    step,
                    wh::observe_reply{
                        .step_index = step, .status = wh::phase_status::host_fault, .fault_message = message });
            }
            return outcome;
        }

        void sleep_interruptible(const std::chrono::milliseconds duration)
        {
            const auto deadline = clock::now() + duration;
            while (!stopping.load() && clock::now() < deadline)
            {
                std::this_thread::sleep_for(
                    std::min<clock::duration>(std::chrono::milliseconds{ 10 }, deadline - clock::now()));
            }
        }

        // The model's compute time and its World requests; returns the requests made
        std::uint32_t run_model(const host_phase_script& script, const std::uint64_t step)
        {
            beat.silence(!script.heartbeats);
            sleep_interruptible(script.delay);
            beat.silence(false);

            std::uint32_t made = 0;
            const auto rpc = [&](const keys::world_method method)
            { return checked_key(keys::session_world_rpc(session_id, load->world_id, method)); };
            for (std::uint32_t index = 0; index < script.ground_requests + script.ideal_objects_requests; ++index)
            {
                const bool ground = index < script.ground_requests;
                const wh::request_prefix prefix{ .host_id = scenario_id,
                                                 .step_index = step,
                                                 .request_index = next_request_index++ };
                host_request_record record{ .step = step, .request_index = prefix.request_index, .ground = ground };
                try
                {
                    if (ground)
                    {
                        record.status =
                            call<wh::ground_reply>(
                                session,
                                rpc(keys::world_method::ground),
                                wh::ground_request{ .prefix = prefix,
                                                    .query = wh::ground_points{ { Eigen::Vector3d::Zero() } } },
                                options.world_timeout,
                                step)
                                .status;
                    }
                    else
                    {
                        record.status = call<wh::ideal_objects_reply>(
                                            session,
                                            rpc(keys::world_method::ideal_objects),
                                            wh::ideal_objects_request{ .prefix = prefix },
                                            options.world_timeout,
                                            step)
                                            .status;
                    }
                }
                catch (const fake_error&)
                {
                    record.status = wh::request_status::failed;
                }
                ++made;
                const std::scoped_lock lock{ shared_mutex };
                request_log.push_back(record);
            }
            return made;
        }

        phase_outcome run_advance(const std::uint64_t step, const std::int64_t time_ns)
        {
            const host_phase_script script = script_for(step).advance;
            const auto start = clock::now();
            const std::uint32_t requests = run_model(script, step);
            if (script.fault)
            {
                return fault_outcome(wh::host_phase::advance, step, *script.fault);
            }
            // Step 0 returns the initial state; later steps drive straight on at the initial speed
            protocol::vehicle_state vehicle = load->initial_state;
            vehicle.simulation_time_ns = time_ns;
            vehicle.pose.position.x() += vehicle.speed * static_cast<double>(time_ns) * 1e-9;
            const wh::advance_reply reply{ .step_index = step,
                                           .vehicle_state = vehicle,
                                           .request_count = requests,
                                           .timings = { { "advance", microseconds_since(start) } } };
            return { .phase = wh::host_phase::advance, .step = step, .reply = encode_frame(step, reply) };
        }

        phase_outcome
            run_observe(const std::uint64_t step, const std::int64_t, const std::vector<wh::sensor_range>& ranges)
        {
            const host_phase_script script = script_for(step).observe;
            const auto start = clock::now();

            // The host waits for every sample of the step before it calls the model (02a §3.3)
            {
                std::unique_lock lock{ shared_mutex };
                const bool complete = samples_changed.wait_for(
                    lock,
                    options.sample_timeout,
                    [&]
                    {
                        for (const wh::sensor_range& range : ranges)
                        {
                            const auto found = received.find(range.sensor_id);
                            for (std::uint64_t sequence = range.first; sequence < range.end; ++sequence)
                            {
                                if (found == received.end() || !found->second.contains(sequence))
                                {
                                    return false;
                                }
                            }
                        }
                        return true;
                    });
                if (!complete)
                {
                    lock.unlock();
                    return fault_outcome(wh::host_phase::observe, step, "the step's samples didn't arrive");
                }
            }

            const std::uint32_t requests = run_model(script, step);
            if (script.fault)
            {
                return fault_outcome(wh::host_phase::observe, step, *script.fault);
            }

            // The belief and debug stream goes out before the reply, so its range is already on the wire
            set_phase(wh::host_phase::publishing, step);
            phase_outcome outcome{ .phase = wh::host_phase::observe, .step = step };
            const std::uint64_t first = stream_sequence;
            for (const host_stream_message& message : script.messages)
            {
                message_buffer frame = message.encode(stream_sequence++);
                publisher& target = scene.at(message.channel);
                outcome.puts.push_back({ &target, frame.clone() });
                (void)target.put(std::move(frame));
            }
            const wh::observe_reply reply{ .step_index = step,
                                           .stream_first = first,
                                           .stream_end = stream_sequence,
                                           .request_count = requests,
                                           .timings = { { "observe", microseconds_since(start) } } };
            outcome.reply = encode_frame(step, reply);
            return outcome;
        }

        void finish_phase(phase_outcome outcome)
        {
            if (executor.joinable())
            {
                executor.join();
            }
            busy = false;
            if (outcome.fault)
            {
                set_state(wh::host_state::faulted);
            }
            else if (outcome.phase == wh::host_phase::advance)
            {
                set_state(wh::host_state::advanced);
            }
            else
            {
                next_step = outcome.step + 1;
                set_state(wh::host_state::ready);
            }
            beat.stop();

            (void)operation_query->reply(outcome.reply.clone());
            operation_query.reset();
            for (incoming_query& query : held)
            {
                (void)query.reply(outcome.reply.clone());
            }
            held.clear();

            if (outcome.fault)
            {
                failed = std::move(outcome);
            }
            else
            {
                phase_cache cache{ .step = outcome.step,
                                   .reply = std::move(outcome.reply),
                                   .puts = std::move(outcome.puts) };
                (outcome.phase == wh::host_phase::advance ? last_advance : last_observe) = std::move(cache);
            }
            run_deferred();
        }
    };

    fake_host::fake_host(network::session& session, fake_host_options options) :
        impl_{ std::make_unique<impl>(session, std::move(options)) }
    {
        impl_->service.run([this] { impl_->start(); });
    }

    fake_host::~fake_host()
    {
        impl_->shut_down();
    }

    void fake_host::script_step(const std::uint64_t step, host_step_script script)
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        impl_->scripts[step] = std::move(script);
    }

    network::protocol::world_host::host_state fake_host::state() const
    {
        return impl_->current_state();
    }

    std::string fake_host::bound_session() const
    {
        const std::scoped_lock lock{ impl_->status_mutex };
        return impl_->bound_session_id;
    }

    std::string fake_host::session_host_id() const
    {
        const std::scoped_lock lock{ impl_->status_mutex };
        return impl_->bound_host_id;
    }

    int fake_host::executions(const std::uint64_t step, const network::protocol::world_host::host_phase phase) const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        const auto found = impl_->execution_counts.find({ step, phase });
        return found == impl_->execution_counts.end() ? 0 : found->second;
    }

    int fake_host::loads() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->load_count;
    }

    std::map<std::uint64_t, network::message_buffer> fake_host::samples(const std::uint32_t sensor_id) const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        std::map<std::uint64_t, network::message_buffer> copies;
        if (const auto found = impl_->received.find(sensor_id); found != impl_->received.end())
        {
            for (const auto& [sequence, frame] : found->second)
            {
                copies.emplace(sequence, frame.clone());
            }
        }
        return copies;
    }

    std::vector<host_request_record> fake_host::requests() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->request_log;
    }

    std::vector<std::string> fake_host::enabled_layers() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->layers;
    }
} // namespace avis::tests
