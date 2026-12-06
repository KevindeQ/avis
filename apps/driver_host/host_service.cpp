#include "driver_host/host_service.h"

#include "application/service_support.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/key_expressions.h"

#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace keys = network::keys;
        namespace protocol = network::protocol;
        namespace control = network::protocol::host;
        namespace wh = network::protocol::world_host;

        using application::completion_gate;
        using application::decode_request;
        using application::work_queue;
        using network::incoming_query;
        using state_kind = wh::host_state;

        constexpr network::publisher_options status_publisher_options{ .reliability = network::reliability::best_effort,
                                                                       .congestion =
                                                                           network::congestion_control::drop };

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
            case state_kind::ready:
                return "ready";
            case state_kind::advancing:
                return "advancing";
            case state_kind::advanced:
                return "advanced";
            case state_kind::observing:
                return "observing";
            case state_kind::faulted:
                return "faulted";
            }
            return "unknown";
        }
    } // namespace

    struct host_service::impl
    {
        impl(
            network::session& session_in,
            run_executor& executor_in,
            host_description description_in,
            host_service_options options_in) :
            session{ session_in },
            executor{ executor_in },
            description{ std::move(description_in) },
            options{ std::move(options_in) }
        {}

        network::session& session;
        run_executor& executor;
        const host_description description;
        const host_service_options options;
        std::unique_ptr<work_queue> queue;
        std::shared_ptr<completion_gate> gate = std::make_shared<completion_gate>();
        std::shared_ptr<spdlog::logger> log = log::get("driver_host");

        // ---- Read from any thread

        mutable std::mutex shared_mutex;
        state_kind shared_state = state_kind::unbound;
        run_binding shared_binding;

        // ---- The service thread's

        state_kind state = state_kind::unbound;
        run_binding bound; // empty when unbound
        std::optional<network::liveliness_token> presence;
        std::vector<network::queryable> discovery;
        std::vector<network::queryable> session_queryables;
        std::optional<network::liveliness_token> session_presence;
        std::optional<network::publisher> status_publisher;
        std::optional<network::liveliness_watch> workbench_watch;
        std::uint64_t status_sequence = 0;

        // The run
        std::optional<network::liveliness_watch> world_watch;
        // In debug mode, the World's or the Workbench's token gone and not yet given up on (02 §8.1)
        std::optional<std::uint64_t> world_grace;
        std::optional<std::uint64_t> workbench_grace;
        std::uint64_t run_number = 0; // tells this run's World watch from an earlier run's
        std::uint64_t next_step = 0; // the one advance is expected for
        std::optional<wh::advance_reply> last_advance; // the current step's, or the faulted one's
        std::optional<wh::observe_reply> last_observe; // of the step of last_advance

        // The operation in progress
        bool busy = false;
        bool unloading = false; // its state is still the run's, and it sends no heartbeat
        wh::host_phase operation_phase = wh::host_phase::loading;
        std::uint64_t operation_step = 0; // 0 for a load
        std::optional<incoming_query> operation_query;
        std::vector<incoming_query> held; // repeats of the phase in progress
        std::deque<work_queue::work> deferred;
        std::optional<std::uint64_t> beat_id;
        bool stopping = false;

        template<typename T>
        void answer(incoming_query& query, const T& message, const std::uint64_t sequence = 0)
        {
            application::answer(*log, query, message, sequence);
        }

        // ---- Setup and shutdown

        result<void> declare_discovery()
        {
            auto presence_key = keys::host_liveliness(description.host_id);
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
                auto declared = declare(keys::host_rpc(description.host_id, method), handler);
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

        bool is_bound() const noexcept
        {
            return !bound.session_id.empty();
        }

        bool has_run() const noexcept
        {
            return state != state_kind::unbound && state != state_kind::connected && state != state_kind::loading;
        }

        // The run's state in the service; the executor's is dropped by unload or replaced by load
        void drop_run()
        {
            world_watch.reset();
            end_grace(world_grace);
            ++run_number;
            next_step = 0;
            last_advance.reset();
            last_observe.reset();
        }

        // ---- host_status (02a §3.4)

        void publish_status()
        {
            if (!status_publisher)
            {
                return;
            }
            const run_progress progress = executor.progress();
            const wh::host_status status{
                .state = state,
                .step_index = operation_step,
                .phase = progress.phase,
                .phase_elapsed_ms = progress.phase_elapsed_ms,
                .debug_mode = static_cast<std::uint8_t>(description.debug_mode.enabled ? 1 : 0),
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

        // ---- Operations

        // A load or a phase starts: a heartbeat at once, then every interval
        void begin_operation(const state_kind running, const wh::host_phase phase, const std::uint64_t step)
        {
            busy = true;
            operation_phase = phase;
            operation_step = step;
            if (running != state_kind::loading)
            {
                for (application::session_endpoints* const endpoints : options.endpoints)
                {
                    endpoints->step_started(step);
                }
            }
            set_state(running);
            publish_status();
            schedule_beat();
        }

        // It ended: once more, with the new state, then the deferred requests
        void end_operation(const state_kind next)
        {
            busy = false;
            if (beat_id)
            {
                queue->cancel(*beat_id);
                beat_id.reset();
            }
            for (application::session_endpoints* const endpoints : options.endpoints)
            {
                endpoints->step_ended();
            }
            set_state(next);
            publish_status();
            apply_deferred();
        }

        // In order, until one starts an operation
        void apply_deferred()
        {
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

        // Has the executor drop the run, if there is one, then does `then` on the service thread
        void unload_run(work_queue::work then)
        {
            if (!has_run())
            {
                then();
                return;
            }
            busy = true;
            unloading = true;
            executor.unload(
                [gate = gate, this, then = std::move(then)]() mutable
                {
                    gate->post(
                        [this, then = std::move(then)]() mutable
                        {
                            busy = false;
                            unloading = false;
                            drop_run();
                            set_state(state_kind::connected);
                            then();
                            apply_deferred();
                        });
                });
        }

        // ---- Discovery and binding (02 §5.3, §5.4)

        void on_describe(incoming_query query)
        {
            control::describe_reply reply{
                .host_id = description.host_id,
                .host_version = description.host_version,
                .host_name = description.host_name,
                .build_id = description.build_id,
                .protocol_major = network::workbench_host_protocol.major,
                .protocol_minor = network::workbench_host_protocol.minor,
                .world_host_api_major = network::world_host_api.major,
                .world_host_api_minor = network::world_host_api.minor,
                .binding = is_bound() ? protocol::binding{ .state = protocol::binding_state::bound,
                                                           .session_id = bound.session_id } :
                                        protocol::binding{},
                .models = description.models,
                .debug_mode = description.debug_mode,
            };
            answer(query, reply);
        }

        void on_connect(incoming_query query)
        {
            auto request = decode_request<control::connect_request>(query.payload());
            if (!request)
            {
                (void)query.reply_error(network::message_buffer{});
                return;
            }
            const run_binding wanted{ .session_id = std::move(request->session_id),
                                      .host_id = request->as_host_id.empty() ? description.host_id :
                                                                               std::move(request->as_host_id) };
            control::connect_reply reply{ .status = protocol::connect_status::ok, .id = wanted.host_id };
            if (request->protocol_major != network::workbench_host_protocol.major)
            {
                reply = { .status = protocol::connect_status::version_mismatch, .id = description.host_id };
            }
            else if (is_bound() && bound != wanted)
            {
                // Another session, or this one under another id: the slot is fixed while the host is bound
                reply = { .status = protocol::connect_status::busy, .id = bound.host_id };
            }
            else if (!is_bound())
            {
                if (auto done = bind(wanted); !done)
                {
                    log->error(
                        "couldn't bind to session {} as '{}': {}",
                        wanted.session_id,
                        wanted.host_id,
                        done.error().message);
                    unbind();
                    (void)query.reply_error(network::message_buffer{});
                    return;
                }
                log->info(
                    "bound to session {} as '{}' (Workbench {})",
                    bound.session_id,
                    bound.host_id,
                    request->workbench_version);
            }
            answer(query, reply);
        }

        result<void> bind(const run_binding& wanted)
        {
            if (!keys::is_valid_id(wanted.session_id) || !keys::is_valid_id(wanted.host_id))
            {
                return std::unexpected{ network::make_error(
                    network::network_error_kind::invalid_key_expression,
                    "the session id or the host id can't be part of a key") };
            }
            bound = wanted;
            for (const auto [method, handler] : { std::pair{ keys::host_method::disconnect, &impl::on_disconnect },
                                                  std::pair{ keys::host_method::load, &impl::on_load },
                                                  std::pair{ keys::host_method::unload, &impl::on_unload },
                                                  std::pair{ keys::host_method::layers, &impl::on_layers },
                                                  std::pair{ keys::host_method::advance, &impl::on_advance },
                                                  std::pair{ keys::host_method::observe, &impl::on_observe } })
            {
                auto declared = declare(keys::session_host_rpc(bound.session_id, bound.host_id, method), handler);
                if (!declared)
                {
                    return std::unexpected{ std::move(declared).error() };
                }
                session_queryables.push_back(std::move(*declared));
            }

            for (application::session_endpoints* const endpoints : options.endpoints)
            {
                if (auto done = endpoints->bind(bound.session_id, bound.host_id); !done)
                {
                    return done;
                }
            }

            auto status_key = keys::host_status(bound.session_id, bound.host_id);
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

            auto workbench_key = keys::workbench_liveliness(bound.session_id);
            if (!workbench_key)
            {
                return std::unexpected{ std::move(workbench_key).error() };
            }
            auto watch = session.watch_liveliness(
                *workbench_key,
                [this, watched = bound.session_id](std::string_view, const network::liveliness_event event)
                {
                    if (event == network::liveliness_event::disappeared)
                    {
                        queue->post([this, watched] { on_workbench_disappeared(watched); });
                    }
                    else
                    {
                        queue->post([this, watched] { on_workbench_appeared(watched); });
                    }
                });
            if (!watch)
            {
                return std::unexpected{ std::move(watch).error() };
            }
            workbench_watch.emplace(std::move(*watch));

            // Last: whoever sees the host in the session can ask it
            auto presence_key = keys::session_host_liveliness(bound.session_id, bound.host_id);
            if (!presence_key)
            {
                return std::unexpected{ std::move(presence_key).error() };
            }
            auto token = session.declare_liveliness(*presence_key);
            if (!token)
            {
                return std::unexpected{ std::move(token).error() };
            }
            session_presence.emplace(std::move(*token));

            {
                const std::scoped_lock lock{ shared_mutex };
                shared_binding = bound;
            }
            set_state(state_kind::connected);
            return {};
        }

        void unbind()
        {
            drop_run();
            session_presence.reset();
            session_queryables.clear();
            status_publisher.reset();
            workbench_watch.reset();
            end_grace(workbench_grace);
            if (is_bound())
            {
                log->info("unbound from session {}", bound.session_id);
            }
            // After the last of the session's records
            for (application::session_endpoints* const endpoints : options.endpoints | std::views::reverse)
            {
                endpoints->unbind();
            }
            bound = {};
            {
                const std::scoped_lock lock{ shared_mutex };
                shared_binding = {};
            }
            set_state(state_kind::unbound);
        }

        // ---- Debug mode's patience with the others (02 §8.1)
        //
        // A host thawing from a breakpoint finds the World's and the Workbench's links silent for longer than their
        // leases, and its Zenoh drops them, with their tokens: they're back once the links are made again, a moment
        // later. So in debug mode a token that goes is given debug_peer_grace to come back before the host acts on it.

        void end_grace(std::optional<std::uint64_t>& grace)
        {
            if (grace)
            {
                queue->cancel(*grace);
                grace.reset();
            }
        }

        void on_workbench_disappeared(const std::string& watched)
        {
            if (watched != bound.session_id)
            {
                return;
            }
            if (!description.debug_mode.enabled)
            {
                on_workbench_gone(watched);
                return;
            }
            if (workbench_grace)
            {
                return;
            }
            log->warn(
                "the Workbench of session {} is gone; in debug mode the host waits {} s for it to come back",
                watched,
                std::chrono::duration_cast<std::chrono::seconds>(options.debug_peer_grace).count());
            workbench_grace = queue->post_after(
                options.debug_peer_grace,
                [this, watched]
                {
                    workbench_grace.reset();
                    on_workbench_gone(watched);
                });
        }

        void on_workbench_appeared(const std::string& watched)
        {
            if (watched != bound.session_id || !workbench_grace)
            {
                return;
            }
            end_grace(workbench_grace);
            log->info("the Workbench of session {} is back", watched);
        }

        void on_world_disappeared(const std::uint64_t run)
        {
            if (run != run_number)
            {
                return;
            }
            if (!description.debug_mode.enabled)
            {
                on_world_gone(run);
                return;
            }
            if (world_grace)
            {
                return;
            }
            log->warn(
                "the World is gone; in debug mode the host waits {} s for it to come back",
                std::chrono::duration_cast<std::chrono::seconds>(options.debug_peer_grace).count());
            world_grace = queue->post_after(
                options.debug_peer_grace,
                [this, run]
                {
                    world_grace.reset();
                    on_world_gone(run);
                });
        }

        void on_world_appeared(const std::uint64_t run)
        {
            if (run != run_number || !world_grace)
            {
                return;
            }
            end_grace(world_grace);
            log->info("the World is back");
        }

        void on_workbench_gone(const std::string& watched)
        {
            if (watched != bound.session_id)
            {
                return; // an earlier session's watch
            }
            if (busy)
            {
                deferred.push_back([this, watched] { on_workbench_gone(watched); });
                return;
            }
            log->info("the Workbench of session {} is gone", bound.session_id);
            unload_run([this] { unbind(); });
        }

        void on_disconnect(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_disconnect))
            {
                return;
            }
            unload_run(
                [this, query = std::move(query)]() mutable
                {
                    unbind();
                    answer(query, control::disconnect_reply{});
                });
        }

        // ---- load, unload, layers (02 §5.8, §5.9)

        void on_unload(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_unload))
            {
                return;
            }
            if (has_run())
            {
                log->info("unloading the run, as asked");
            }
            unload_run([this, query = std::move(query)]() mutable
                       { answer(query, control::unload_reply{}); }); // with nothing loaded, an ok no-op
        }

        void on_load(incoming_query query)
        {
            if (defer_if_busy(query, &impl::on_load) || stopping || !is_bound())
            {
                return;
            }
            auto request = decode_request<control::load_request>(query.payload());
            if (!request)
            {
                answer(
                    query,
                    control::load_reply{ .status = control::load_status::invalid_setup,
                                         .message = "the load request doesn't decode" });
                return;
            }
            // connected; or ready, advanced or faulted: the run restarts at step 0
            drop_run();
            // From here on, so a World lost while the host registers with it isn't missed
            const auto watched = watch_world(request->world_id);
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::loading, wh::host_phase::loading, 0);
            log->info("loading for the World '{}' as host {}", request->world_id, request->host_index);
            if (!watched)
            {
                // A restart has a run to drop; without one the executor's unload is a no-op
                executor.unload(
                    [gate = gate, this, message = watched.error().message]() mutable
                    {
                        gate->post(
                            [this, message = std::move(message)]
                            {
                                on_load_done(
                                    { .status = control::load_status::load_failed,
                                      .message = std::format("couldn't watch the World: {}", message) });
                            });
                    });
                return;
            }
            executor.load(
                bound,
                std::move(*request),
                [gate = gate, this](control::load_reply reply) mutable
                { gate->post([this, reply = std::move(reply)]() mutable { on_load_done(std::move(reply)); }); });
        }

        result<void> watch_world(const std::string& world_id)
        {
            auto key = keys::world_liveliness(world_id);
            if (!key)
            {
                return std::unexpected{ std::move(key).error() };
            }
            auto watch = session.watch_liveliness(
                *key,
                [this, run = run_number](std::string_view, const network::liveliness_event event)
                {
                    if (event == network::liveliness_event::disappeared)
                    {
                        queue->post([this, run] { on_world_disappeared(run); });
                    }
                    else
                    {
                        queue->post([this, run] { on_world_appeared(run); });
                    }
                });
            if (!watch)
            {
                return std::unexpected{ std::move(watch).error() };
            }
            world_watch.emplace(std::move(*watch));
            return {};
        }

        void on_world_gone(const std::uint64_t run)
        {
            if (run != run_number)
            {
                return; // an earlier run's watch
            }
            if (busy)
            {
                deferred.push_back([this, run] { on_world_gone(run); });
                return;
            }
            if (has_run())
            {
                log->warn("the World is gone: unloading the run");
                unload_run([] {});
            }
        }

        void on_load_done(control::load_reply reply)
        {
            const bool ok = reply.status == control::load_status::ok;
            if (ok)
            {
                log->info("loaded: {} sensors", reply.sensors.size());
            }
            else
            {
                log->warn("the load failed: {}", reply.message);
                drop_run();
            }
            finish(reply, 0, ok ? state_kind::ready : state_kind::connected);
        }

        void on_layers(incoming_query query)
        {
            const auto request = decode_request<control::layers_request>(query.payload());
            if (!request)
            {
                answer(query, control::layers_reply{ .status = protocol::reply_status::failed });
                return;
            }
            answer(query, control::layers_reply{ .known_layers = executor.set_layers(request->enabled_layers) });
        }

        // ---- advance, observe (02a §3.2, §3.3, §3.5, §3.6)

        static std::string out_of_order_text(const state_kind state, const std::uint64_t next)
        {
            switch (state)
            {
            case state_kind::unbound:
            case state_kind::connected:
            case state_kind::loading:
                return "no run is loaded";
            case state_kind::ready:
                return std::format("the host expects advance {}", next);
            case state_kind::advancing:
                return std::format("the host is in advance {}", next);
            case state_kind::advanced:
                return std::format("the host expects observe {}", next);
            case state_kind::observing:
                return std::format("the host is in observe {}", next);
            case state_kind::faulted:
                return "the host has faulted: only a load, an unload or a disconnect leaves that state";
            }
            return {};
        }

        template<typename Reply>
        void refuse(incoming_query& query, const std::uint64_t step)
        {
            answer(
                query,
                Reply{ .step_index = step,
                       .status = wh::phase_status::out_of_order,
                       .fault_message = out_of_order_text(state, next_step) },
                step);
        }

        // What both phases have in common: a repeat of the one in progress, and of the one last answered. True when the
        // query is dealt with.
        template<typename Reply>
        bool handle_repeat(
            incoming_query& query,
            const std::uint64_t step,
            const wh::host_phase phase,
            const std::optional<Reply>& last)
        {
            if (unloading)
            {
                refuse<Reply>(query, step);
                return true;
            }
            if (busy && operation_phase == phase && step == operation_step)
            {
                held.push_back(std::move(query)); // answered once, with the same result
                return true;
            }
            if (!last || last->step_index != step)
            {
                return false;
            }
            if (busy || state == state_kind::faulted)
            {
                // Another phase runs, or the run has faulted: nothing is published again
                answer(query, *last, step);
                return true;
            }
            const state_kind before = state;
            operation_query.emplace(std::move(query));
            begin_operation(
                phase == wh::host_phase::advance ? state_kind::advancing : state_kind::observing, phase, step);
            executor.replay(
                phase,
                step,
                [gate = gate, this, before, reply = *last]() mutable
                { gate->post([this, before, reply = std::move(reply)] { finish(reply, reply.step_index, before); }); });
            return true;
        }

        void on_advance(incoming_query query)
        {
            const auto request = decode_request<wh::advance_request>(query.payload());
            if (!request)
            {
                answer(
                    query,
                    wh::advance_reply{ .status = wh::phase_status::host_fault,
                                       .fault_message = "the advance request doesn't decode" });
                return;
            }
            const std::uint64_t step = request->step_index;
            if (handle_repeat(query, step, wh::host_phase::advance, last_advance))
            {
                return;
            }
            if (state != state_kind::ready || step != next_step)
            {
                refuse<wh::advance_reply>(query, step);
                return;
            }
            last_advance.reset();
            last_observe.reset();
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::advancing, wh::host_phase::advance, step);
            executor.advance(
                *request,
                [gate = gate, this](wh::advance_reply reply) mutable
                {
                    gate->post([this, reply = std::move(reply)]() mutable
                               { on_phase_done(std::move(reply), last_advance, state_kind::advanced); });
                });
        }

        void on_observe(incoming_query query)
        {
            auto request = decode_request<wh::observe_request>(query.payload());
            if (!request)
            {
                answer(
                    query,
                    wh::observe_reply{ .status = wh::phase_status::host_fault,
                                       .fault_message = "the observe request doesn't decode" });
                return;
            }
            const std::uint64_t step = request->step_index;
            if (handle_repeat(query, step, wh::host_phase::observe, last_observe))
            {
                return;
            }
            if (state != state_kind::advanced || step != next_step)
            {
                refuse<wh::observe_reply>(query, step);
                return;
            }
            operation_query.emplace(std::move(query));
            begin_operation(state_kind::observing, wh::host_phase::observe, step);
            executor.observe(
                std::move(*request),
                [gate = gate, this](wh::observe_reply reply) mutable
                {
                    gate->post(
                        [this, reply = std::move(reply)]() mutable
                        {
                            if (reply.status == wh::phase_status::ok)
                            {
                                ++next_step;
                            }
                            on_phase_done(std::move(reply), last_observe, state_kind::ready);
                        });
                });
        }

        template<typename Reply>
        void on_phase_done(Reply reply, std::optional<Reply>& last, const state_kind next)
        {
            reply.step_index = operation_step; // the executor's echo isn't trusted for the state machine
            const bool ok = reply.status == wh::phase_status::ok;
            if (!ok)
            {
                log->warn(
                    "{} {} faulted: {}",
                    operation_phase == wh::host_phase::advance ? "advance" : "observe",
                    operation_step,
                    reply.fault_message);
            }
            last = reply;
            finish(reply, operation_step, ok ? next : state_kind::faulted);
        }

        // Answers the operation's query and the held ones, after the state is the new one, so a request that follows
        // the reply finds it; then ends the operation
        template<typename Reply>
        void finish(const Reply& reply, const std::uint64_t sequence, const state_kind next)
        {
            set_state(next);
            if (operation_query)
            {
                answer(*operation_query, reply, sequence);
                operation_query.reset();
            }
            for (incoming_query& query : held)
            {
                answer(query, reply, sequence);
            }
            held.clear();
            end_operation(next);
        }
    };

    result<std::unique_ptr<host_service>> host_service::start(
        network::session& session,
        run_executor& executor,
        threading::thread_pool& pool,
        host_description description,
        host_service_options options)
    {
        auto state = std::make_unique<impl>(session, executor, std::move(description), std::move(options));
        auto queue = work_queue::start(pool, "host-service", "driver_host");
        if (!queue)
        {
            return std::unexpected{ std::move(queue).error() };
        }
        state->queue = std::move(*queue);
        state->gate->queue = state->queue.get();

        result<void> declared;
        state->queue->run([&] { declared = state->declare_discovery(); });
        std::unique_ptr<host_service> service{ new host_service{ std::move(state) } };
        if (!declared)
        {
            return std::unexpected{ std::move(declared).error() };
        }
        service->impl_->log->info("host '{}' discoverable", service->impl_->description.host_id);
        return service;
    }

    host_service::host_service(std::unique_ptr<impl> state) noexcept : impl_{ std::move(state) } {}

    host_service::~host_service()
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

    network::protocol::world_host::host_state host_service::state() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->shared_state;
    }

    run_binding host_service::binding() const
    {
        const std::scoped_lock lock{ impl_->shared_mutex };
        return impl_->shared_binding;
    }
} // namespace avis::driver_host
