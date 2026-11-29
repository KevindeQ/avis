#include "world/world_service.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/registration.h"

#include <atomic>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <ranges>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace keys = network::keys;
        namespace protocol = network::protocol;
        namespace control = network::protocol::world;
        namespace wh = network::protocol::world_host;

        using network::incoming_query;
        using state_kind = protocol::world_state;

        constexpr network::publisher_options status_publisher_options{ .reliability = network::reliability::best_effort,
                                                                       .congestion =
                                                                           network::congestion_control::drop };

        template<typename T>
        std::optional<T> decode(const std::span<const std::byte> frame)
        {
            auto decoded = network::decode_message<T>(frame);
            if (!decoded)
            {
                return std::nullopt;
            }
            return std::move(decoded->second);
        }

        // Answers `query` with `message`; a failed reply (the querier gone) is logged, not an error of the World
        template<typename T>
        void answer(incoming_query& query, const T& message, const std::uint64_t sequence = 0)
        {
            auto frame = network::encode_message(sequence, message);
            if (!frame)
            {
                log::get("world")->error("couldn't encode the reply on {}: {}", query.key(), frame.error().message);
                (void)query.reply_error(network::message_buffer{});
                return;
            }
            if (auto replied = query.reply(std::move(*frame)); !replied)
            {
                log::get("world")->debug("the reply on {} wasn't sent: {}", query.key(), replied.error().message);
            }
        }

        std::string_view state_name(const state_kind state) noexcept
        {
            switch (state)
            {
            case state_kind::unbound:
                return "unbound";
            case state_kind::connected:
                return "connected";
            case state_kind::loading:
                return "loading";
            case state_kind::waiting_for_hosts:
                return "waiting_for_hosts";
            case state_kind::ready:
                return "ready";
            case state_kind::stepping:
                return "stepping";
            case state_kind::faulted:
                return "faulted";
            case state_kind::ended:
                return "ended";
            }
            return "unknown";
        }

        std::string_view status_name(const control::step_status status) noexcept
        {
            switch (status)
            {
            case control::step_status::ok:
                return "ok";
            case control::step_status::host_fault:
                return "host_fault";
            case control::step_status::host_unresponsive:
                return "host_unresponsive";
            case control::step_status::host_lost:
                return "host_lost";
            case control::step_status::data_error:
                return "data_error";
            case control::step_status::world_fault:
                return "world_fault";
            case control::step_status::not_ready:
                return "not_ready";
            case control::step_status::out_of_order:
                return "out_of_order";
            case control::step_status::end_of_data:
                return "end_of_data";
            }
            return "unknown";
        }

        control::step_result step_status_only(const std::uint64_t step, const control::step_status status)
        {
            return { .step_index = step, .status = status };
        }

        // Where the executor's completions go: the service thread while the service lives, nowhere after
        struct completion_gate
        {
            std::mutex mutex;
            work_queue* queue = nullptr;

            void post(work_queue::work item)
            {
                const std::scoped_lock lock{ mutex };
                if (queue != nullptr)
                {
                    queue->post(std::move(item));
                }
            }
        };
    } // namespace

    struct world_service::impl
    {
        impl(
            network::session& session_in,
            run_executor& executor_in,
            world_description description_in,
            world_service_options options_in) :
            session{ session_in },
            executor{ executor_in },
            description{ std::move(description_in) },
            options{ std::move(options_in) }
        {}

        network::session& session;
        run_executor& executor;
        const world_description description;
        const world_service_options options;
        std::unique_ptr<work_queue> queue;
        std::shared_ptr<completion_gate> gate = std::make_shared<completion_gate>();
        std::shared_ptr<spdlog::logger> log = log::get("world");

        // ---- Read from any thread

        mutable std::mutex shared_mutex;
        state_kind shared_state = state_kind::unbound;
        std::string shared_session;

        // ---- The service thread's

        state_kind state = state_kind::unbound;
        std::string session_id;
        std::optional<network::liveliness_token> presence;
        std::vector<network::queryable> discovery;
        std::vector<network::queryable> control_queryables;
        std::optional<network::publisher> status_publisher;
        std::optional<network::liveliness_watch> workbench_watch;
        std::uint64_t status_sequence = 0;

        // The run
        std::uint64_t step_count = 0;
        std::uint64_t next_step = 0;
        std::optional<control::step_result> last_result; // next_step − 1's, or the faulted step's
        bool resumable = false; // faulted on host_unresponsive: a retry resumes the step

        // The operation in progress
        bool busy = false;
        bool replaying = false;
        state_kind state_before_replay = state_kind::ready;
        std::uint64_t operation_step = 0; // the step executed, resumed or replayed; 0 for a load
        std::optional<incoming_query> operation_query;
        std::vector<incoming_query> held; // retries of the step in progress
        std::deque<work_queue::work> deferred;
        std::optional<std::uint64_t> beat_id;
        bool stopping = false;

        // ---- Setup and shutdown

        result<void> declare_discovery()
        {
            auto presence_key = keys::world_liveliness(description.world_id);
            if (!presence_key)
            {
                return std::unexpected{ std::move(presence_key).error() };
            }
            auto token = session.declare_liveliness(*presence_key);
            if (!token)
            {
                return std::unexpected{ std::move(token).error() };
            }
            presence.emplace(std::move(*token));
            for (const auto [method, handler] : { std::pair{ keys::discovery_method::describe, &impl::on_describe },
                                                  std::pair{ keys::discovery_method::connect, &impl::on_connect } })
            {
                auto declared = declare(keys::world_rpc(description.world_id, method), handler);
                if (!declared)
                {
                    return std::unexpected{ std::move(declared).error() };
                }
                discovery.push_back(std::move(*declared));
            }
            return {};
        }

        // A queryable whose queries are handled on the service thread: the Zenoh thread only posts
        result<network::queryable> declare(result<std::string> key, void (impl::*handler)(incoming_query))
        {
            if (!key)
            {
                return std::unexpected{ std::move(key).error() };
            }
            return session.declare_queryable(
                *key,
                [this, handler](incoming_query query)
                {
                    queue->post([this, handler, query = std::move(query)]() mutable
                                { (this->*handler)(std::move(query)); });
                });
        }

        void shut_down()
        {
            stopping = true;
            discovery.clear();
            presence.reset();
            deferred.clear();
            held.clear();
            operation_query.reset();
            if (!busy && state != state_kind::unbound && state != state_kind::connected)
            {
                executor.unload();
            }
            unbind();
        }

        // ---- State

        void set_state(const state_kind value)
        {
            if (state != value)
            {
                log->debug("state {} -> {}", state_name(state), state_name(value));
            }
            state = value;
            const std::scoped_lock lock{ shared_mutex };
            shared_state = value;
        }

        // ---- world_status (02 §5.11)

        void publish_status()
        {
            if (!status_publisher)
            {
                return;
            }
            const run_progress progress = executor.progress();
            const protocol::world_status status{
                .state = state,
                .step_index = operation_step,
                .phase = progress.phase,
                .phase_elapsed_ms = progress.phase_elapsed_ms,
                .waiting_for = progress.waiting_for,
                .stream_published = progress.stream_published,
                .bytes_published = progress.bytes_published,
            };
            auto frame = network::encode_message(status_sequence++, status);
            if (frame)
            {
                (void)status_publisher->put(std::move(*frame)); // best effort
            }
        }

        void beat()
        {
            beat_id.reset();
            if (!busy)
            {
                return;
            }
            publish_status();
            schedule_beat();
        }

        void schedule_beat()
        {
            beat_id = queue->post_after(options.heartbeat_interval, [this] { beat(); });
        }

        // An operation starts: a heartbeat at once, then every interval
        void begin_operation(const state_kind running, const std::uint64_t step)
        {
            busy = true;
            operation_step = step;
            if (running == state_kind::stepping)
            {
                for (session_endpoints* const endpoints : options.endpoints)
                {
                    endpoints->step_started(step);
                }
            }
            set_state(running);
            publish_status();
            schedule_beat();
        }

        // It ended: once more, with the new state, then the deferred requests in order until one starts an operation
        void end_operation(const state_kind next)
        {
            busy = false;
            if (beat_id)
            {
                queue->cancel(*beat_id);
                beat_id.reset();
            }
            for (session_endpoints* const endpoints : options.endpoints)
            {
                endpoints->step_ended();
            }
            set_state(next);
            publish_status();
            while (!busy && !deferred.empty() && !stopping)
            {
                auto work = std::move(deferred.front());
                deferred.pop_front();
                work();
            }
        }

        // Queues `query` for `handler` once the operation in progress returns; false when none runs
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

        // ---- Discovery and binding (02 §5.2, §5.4)

        void on_describe(incoming_query query)
        {
            control::describe_reply reply{
                .world_id = description.world_id,
                .world_version = description.world_version,
                .host_name = description.host_name,
                .protocol_major = network::workbench_world_protocol.major,
                .protocol_minor = network::workbench_world_protocol.minor,
                .world_host_api_major = network::world_host_api.major,
                .world_host_api_minor = network::world_host_api.minor,
                .binding = session_id.empty() ?
                               protocol::binding{} :
                               protocol::binding{ .state = protocol::binding_state::bound, .session_id = session_id },
                .worlds = description.worlds,
                .sensor_models = description.sensor_models,
                .world_services = description.world_services,
                .privileged_requests = description.privileged_requests,
                .gpu = description.gpu,
                .debug_mode = description.debug_mode,
            };
            answer(query, reply);
        }

        void on_connect(incoming_query query)
        {
            const auto request = decode<control::connect_request>(query.payload());
            if (!request)
            {
                (void)query.reply_error(network::message_buffer{});
                return;
            }
            control::connect_reply reply{ .status = protocol::connect_status::ok, .id = description.world_id };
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
                if (auto bound = bind(request->session_id); !bound)
                {
                    log->error("couldn't bind to session {}: {}", request->session_id, bound.error().message);
                    unbind();
                    (void)query.reply_error(network::message_buffer{});
                    return;
                }
                log->info("bound to session {} (Workbench {})", session_id, request->workbench_version);
            }
            answer(query, reply);
        }

        result<void> bind(const std::string& id)
        {
            session_id = id;
            for (const auto [method, handler] :
                 { std::pair{ keys::world_method::disconnect, &impl::on_disconnect },
                   std::pair{ keys::world_method::load, &impl::on_load },
                   std::pair{ keys::world_method::step, &impl::on_step },
                   std::pair{ keys::world_method::unload, &impl::on_unload },
                   std::pair{ keys::world_method::register_vehicle, &impl::on_register_vehicle },
                   std::pair{ keys::world_method::subscribe, &impl::on_subscribe } })
            {
                auto declared = declare(keys::session_world_rpc(session_id, description.world_id, method), handler);
                if (!declared)
                {
                    return std::unexpected{ std::move(declared).error() };
                }
                control_queryables.push_back(std::move(*declared));
            }
            for (session_endpoints* const endpoints : options.endpoints)
            {
                if (auto bound = endpoints->bind(session_id); !bound)
                {
                    return bound;
                }
            }

            auto status_key = keys::world_status(session_id, description.world_id);
            if (!status_key)
            {
                return std::unexpected{ std::move(status_key).error() };
            }
            auto publisher = session.declare_publisher(*status_key, status_publisher_options);
            if (!publisher)
            {
                return std::unexpected{ std::move(publisher).error() };
            }
            status_publisher.emplace(std::move(*publisher));

            auto workbench_key = keys::workbench_liveliness(session_id);
            if (!workbench_key)
            {
                return std::unexpected{ std::move(workbench_key).error() };
            }
            auto watch = session.watch_liveliness(
                *workbench_key,
                [this, watched = session_id](std::string_view, const network::liveliness_event event)
                {
                    if (event == network::liveliness_event::disappeared)
                    {
                        queue->post([this, watched] { on_workbench_gone(watched); });
                    }
                });
            if (!watch)
            {
                return std::unexpected{ std::move(watch).error() };
            }
            workbench_watch.emplace(std::move(*watch));

            {
                const std::scoped_lock lock{ shared_mutex };
                shared_session = session_id;
            }
            set_state(state_kind::connected);
            return {};
        }

        void unbind()
        {
            drop_run();
            control_queryables.clear();
            for (session_endpoints* const endpoints : options.endpoints | std::views::reverse)
            {
                endpoints->unbind();
            }
            status_publisher.reset();
            workbench_watch.reset();
            if (!session_id.empty())
            {
                log->info("unbound from session {}", session_id);
            }
            session_id.clear();
            {
                const std::scoped_lock lock{ shared_mutex };
                shared_session.clear();
            }
            set_state(state_kind::unbound);
        }

        // The run's state in the service; the executor's is dropped by unload
        void drop_run()
        {
            step_count = 0;
            next_step = 0;
            last_result.reset();
            resumable = false;
        }

        bool has_run() const noexcept
        {
            return state == state_kind::waiting_for_hosts || state == state_kind::ready ||
                   state == state_kind::faulted || state == state_kind::ended;
        }

        // Implicit unload, then unbound (02 §7.1)
        void unbind_with_unload()
        {
            if (has_run())
            {
                executor.unload();
            }
            unbind();
        }

        void on_workbench_gone(const std::string& watched)
        {
            if (watched != session_id)
            {
                return; // an earlier session's watch
            }
            if (busy)
            {
                deferred.push_back([this, watched] { on_workbench_gone(watched); });
                return;
            }
            log->info("the Workbench of session {} is gone", session_id);
            unbind_with_unload();
        }

        void on_disconnect(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_disconnect))
            {
                return;
            }
            unbind_with_unload();
            answer(query, control::disconnect_reply{});
        }

        // ---- unload, load (02 §5.5, §5.7)

        void on_unload(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_unload))
            {
                return;
            }
            if (has_run())
            {
                executor.unload();
                drop_run();
                set_state(state_kind::connected);
            }
            answer(query, control::unload_reply{}); // with nothing loaded, an ok no-op
        }

        void on_load(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_load) || stopping || session_id.empty())
            {
                return;
            }
            auto request = decode<control::load_request>(query.payload());
            if (!request)
            {
                answer(
                    query,
                    control::load_reply{ .status = control::load_status::invalid_setup,
                                         .message = "the load request doesn't decode" });
                return;
            }
            // connected, waiting_for_hosts (restarts the load), ready, faulted, ended (restart the run)
            drop_run();
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::loading, 0);
            log->info("loading '{}' with {} hosts", request->scenario_name, request->hosts.size());
            executor.load(
                session_id,
                std::move(*request),
                [gate = gate, this](control::load_reply reply) mutable
                { gate->post([this, reply = std::move(reply)]() mutable { on_load_done(std::move(reply)); }); });
        }

        void on_load_done(control::load_reply reply)
        {
            if (reply.status == control::load_status::ok)
            {
                step_count = reply.step_count;
                log->info("loaded: {} steps; waiting for the hosts", step_count);
            }
            else
            {
                log->warn("the load failed: {}", reply.message);
            }
            if (operation_query)
            {
                answer(*operation_query, reply);
                operation_query.reset();
            }
            if (reply.status == control::load_status::ok)
            {
                // With no host to wait for (or every one already there), the run is ready at once
                end_operation(executor.hosts_ready() ? state_kind::ready : state_kind::waiting_for_hosts);
            }
            else
            {
                end_operation(state_kind::connected);
            }
        }

        // ---- A host's registration (02a §3.1, §4.5): open in waiting_for_hosts only. It closes once every host has
        // subscribed (the run is ready), so it's always closed once step 0 has run.

        std::string registration_closed() const
        {
            if (state == state_kind::waiting_for_hosts)
            {
                return {};
            }
            if (has_run())
            {
                return "registration is closed: every host has registered and subscribed";
            }
            return "no run is loaded";
        }

        void on_register_vehicle(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_register_vehicle))
            {
                return;
            }
            auto request = decode<wh::register_vehicle_request>(query.payload());
            std::string closed = request ? registration_closed() : "the register_vehicle request doesn't decode";
            if (!closed.empty())
            {
                answer(
                    query,
                    wh::register_vehicle_reply{
                        .status = request ? wh::register_status::not_expected : wh::register_status::invalid_mesh,
                        .diagnostics = { { .severity = protocol::severity::error, .message = std::move(closed) } } });
                return;
            }
            const std::string host_id = request->host_id;
            const wh::register_vehicle_reply reply = executor.register_vehicle(std::move(*request));
            log->info("register_vehicle from {}: status {}", host_id, std::to_underlying(reply.status));
            on_hosts_changed(); // the state is the new one when the host has its reply
            answer(query, reply);
        }

        void on_subscribe(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_subscribe))
            {
                return;
            }
            auto request = decode<wh::subscribe_request>(query.payload());
            std::string closed = request ? registration_closed() : "the subscribe request doesn't decode";
            if (!closed.empty())
            {
                answer(
                    query,
                    wh::subscribe_reply{
                        .status = wh::subscribe_status::refused,
                        .diagnostics = { { .severity = protocol::severity::error, .message = std::move(closed) } } });
                return;
            }
            const std::string host_id = request->host_id;
            const std::size_t sensors = request->sensors.size();
            const wh::subscribe_reply reply = executor.subscribe(std::move(*request));
            log->info(
                "subscribe from {} with {} sensors: {}",
                host_id,
                sensors,
                reply.status == wh::subscribe_status::ok ? "ok" : "refused");
            on_hosts_changed(); // the state is the new one when the host has its reply
            answer(query, reply);
        }

        void on_hosts_changed()
        {
            if (!busy && state == state_kind::waiting_for_hosts && executor.hosts_ready())
            {
                log->info("every host registered and subscribed: ready for step 0");
                set_state(state_kind::ready);
            }
        }

        // ---- step (02 §5.6, §7.1, §7.2)

        void on_step(incoming_query query)
        {
            const auto request = decode<control::step_request>(query.payload());
            if (!request)
            {
                answer(query, step_status_only(0, control::step_status::data_error));
                return;
            }
            const std::uint64_t step = request->step_index;
            const auto refuse = [&](const control::step_status status)
            { answer(query, step_status_only(step, status), step); };

            switch (state)
            {
            case state_kind::unbound:
            case state_kind::connected:
            case state_kind::loading:
                refuse(control::step_status::out_of_order);
                return;
            case state_kind::waiting_for_hosts:
                refuse(control::step_status::not_ready);
                return;
            case state_kind::stepping:
                if (step == operation_step)
                {
                    held.push_back(std::move(query)); // the Workbench's retry: answered once, with the same result
                }
                else
                {
                    refuse(control::step_status::out_of_order);
                }
                return;
            case state_kind::ready:
                if (step == next_step)
                {
                    start_step(std::move(query), *request);
                }
                else if (last_result && step == last_result->step_index)
                {
                    start_replay(std::move(query), *request);
                }
                else
                {
                    refuse(control::step_status::out_of_order);
                }
                return;
            case state_kind::faulted:
                if (last_result && step == last_result->step_index)
                {
                    if (resumable)
                    {
                        start_resume(std::move(query), *request);
                    }
                    else
                    {
                        answer(query, *last_result, step); // retrying returns the same result
                    }
                }
                else
                {
                    refuse(control::step_status::out_of_order);
                }
                return;
            case state_kind::ended:
                if (last_result && step == last_result->step_index)
                {
                    start_replay(std::move(query), *request);
                }
                else if (step >= step_count)
                {
                    refuse(control::step_status::end_of_data);
                }
                else
                {
                    refuse(control::step_status::out_of_order);
                }
                return;
            }
        }

        run_executor::step_completion step_done()
        {
            return [gate = gate, this](control::step_result result) mutable
            { gate->post([this, result = std::move(result)]() mutable { on_step_done(std::move(result)); }); };
        }

        void start_step(incoming_query query, const control::step_request& request)
        {
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::stepping, request.step_index);
            executor.step(request, step_done());
        }

        void start_resume(incoming_query query, const control::step_request& request)
        {
            log->info("step {}: resuming after host_unresponsive", request.step_index);
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::stepping, request.step_index);
            executor.resume(request, step_done());
        }

        // A retry of the last committed step: the executor re-publishes, and the cached result is the answer
        void start_replay(incoming_query query, const control::step_request& request)
        {
            replaying = true;
            state_before_replay = state;
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::stepping, request.step_index);
            executor.replay(request, step_done());
        }

        void reply_to_step(const control::step_result& result)
        {
            if (operation_query)
            {
                answer(*operation_query, result, result.step_index);
                operation_query.reset();
            }
            for (incoming_query& query : held)
            {
                answer(query, result, result.step_index);
            }
            held.clear();
        }

        void on_step_done(control::step_result result)
        {
            if (replaying)
            {
                replaying = false;
                reply_to_step(*last_result);
                end_operation(state_before_replay);
                return;
            }

            result.step_index = operation_step; // the executor's echo isn't trusted for the state machine
            last_result = result;
            reply_to_step(result);
            switch (result.status)
            {
            case control::step_status::ok:
                next_step = operation_step + 1;
                resumable = false;
                end_operation(state_kind::ready);
                break;
            case control::step_status::end_of_data:
                next_step = operation_step + 1;
                resumable = false;
                end_operation(state_kind::ended);
                break;
            default:
                resumable = result.status == control::step_status::host_unresponsive;
                log->warn(
                    "step {} faulted: {}{}{}",
                    operation_step,
                    status_name(result.status),
                    result.fault.host_id.empty() ? "" : std::format(", host {}", result.fault.host_id),
                    result.fault.message.empty() ? "" : std::format(": {}", result.fault.message));
                end_operation(state_kind::faulted);
                break;
            }
        }
    };

    result<std::unique_ptr<world_service>> world_service::start(
        network::session& session,
        run_executor& executor,
        threading::thread_pool& pool,
        world_description description,
        world_service_options options)
    {
        auto state = std::make_unique<impl>(session, executor, std::move(description), std::move(options));
        auto queue = work_queue::start(pool, "world-service");
        if (!queue)
        {
            return std::unexpected{ std::move(queue).error() };
        }
        state->queue = std::move(*queue);
        state->gate->queue = state->queue.get();

        result<void> declared;
        state->queue->run([&] { declared = state->declare_discovery(); });
        std::unique_ptr<world_service> service{ new world_service{ std::move(state) } };
        if (!declared)
        {
            return std::unexpected{ std::move(declared).error() };
        }
        service->impl_->log->info("World '{}' discoverable", service->impl_->description.world_id);
        return service;
    }

    world_service::world_service(std::unique_ptr<impl> state) noexcept : impl_{ std::move(state) } {}

    world_service::~world_service()
    {
        if (!impl_)
        {
            return;
        }
        impl_->queue->run([this] { impl_->shut_down(); });
        {
            const std::scoped_lock lock{ impl_->gate->mutex };
            impl_->gate->queue = nullptr;
        }
        impl_->queue->stop();
    }

    void world_service::hosts_changed()
    {
        impl_->gate->post([this] { impl_->on_hosts_changed(); });
    }

    network::protocol::world_state world_service::state() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->shared_state;
    }

    std::string world_service::bound_session() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->shared_session;
    }
} // namespace avis::world
