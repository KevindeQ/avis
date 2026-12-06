#include "simulation/lockstep_coordinator.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/protocol/connection.h"

#include <stdexec/execution.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace protocol = network::protocol;

        constexpr const char* logger_name = "workbench";

        std::string_view name_of(const protocol::world::load_status status) noexcept
        {
            constexpr std::array<std::string_view, 7> names{ "ok",
                                                             "world_not_found",
                                                             "invalid_setup",
                                                             "spawn_not_found",
                                                             "route_not_found",
                                                             "gpu_unsupported",
                                                             "load_failed" };
            const auto index = static_cast<std::size_t>(status);
            return index < names.size() ? names[index] : "unknown";
        }

        std::string_view name_of(const protocol::host::load_status status) noexcept
        {
            constexpr std::array<std::string_view, 6> names{
                "ok", "model_not_found", "invalid_parameters", "invalid_setup", "world_refused", "load_failed"
            };
            const auto index = static_cast<std::size_t>(status);
            return index < names.size() ? names[index] : "unknown";
        }

        std::string_view name_of(const protocol::world::step_status status) noexcept
        {
            constexpr std::array<std::string_view, 9> names{ "ok",        "host_fault",   "host_unresponsive",
                                                             "host_lost", "data_error",   "world_fault",
                                                             "not_ready", "out_of_order", "end_of_data" };
            const auto index = static_cast<std::size_t>(status);
            return index < names.size() ? names[index] : "unknown";
        }

        std::string_view name_of(const protocol::world_phase phase) noexcept
        {
            constexpr std::array<std::string_view, 8> names{ "loading",  "actors",  "advance", "compose",
                                                             "contacts", "sensors", "observe", "publishing" };
            const auto index = static_cast<std::size_t>(phase);
            return index < names.size() ? names[index] : "unknown";
        }

        std::string_view name_of(const protocol::host_wait_phase phase) noexcept
        {
            constexpr std::array<std::string_view, 3> names{ "registering", "advance", "observe" };
            const auto index = static_cast<std::size_t>(phase);
            return index < names.size() ? names[index] : "unknown";
        }

        // A request's error as a failure: a reply that can't be read, the backstop, or the query itself
        lockstep_failure classify(const error& failure) noexcept
        {
            if (failure.domain == error_domain::protocol)
            {
                return lockstep_failure::protocol_error;
            }
            if (network::is_error(failure, network::network_error_kind::query_timeout))
            {
                return lockstep_failure::world_silent;
            }
            return lockstep_failure::request_failed;
        }

        lockstep_failure failure_of(const protocol::world::step_status status) noexcept
        {
            using enum protocol::world::step_status;
            switch (status)
            {
            case host_fault:
                return lockstep_failure::host_fault;
            case host_unresponsive:
                return lockstep_failure::host_unresponsive;
            case host_lost:
                return lockstep_failure::host_lost;
            case data_error:
                return lockstep_failure::data_error;
            case world_fault:
                return lockstep_failure::world_fault;
            default:
                return lockstep_failure::protocol_error; // not_ready, out_of_order: not after a load and in order
            }
        }

        std::string seconds_text(const std::chrono::milliseconds elapsed)
        {
            return std::format("{} s", elapsed.count() / 1000);
        }

        template<typename Reply>
        result<void> status_of(const result<Reply>& reply)
        {
            if (!reply)
            {
                return std::unexpected{ reply.error() };
            }
            if (reply->status != protocol::reply_status::ok)
            {
                return std::unexpected{ make_error(generic_error_kind::logic_error, reply->message) };
            }
            return {};
        }
    } // namespace

    lockstep_coordinator::lockstep_coordinator(lockstep_peers peers, scene_stream* stream, lockstep_options options) :
        peers_{ std::move(peers) },
        stream_{ stream },
        options_{ std::move(options) }
    {
        world_.id = peers_.world->id();
        world_.debug_mode = peers_.world_debug_mode;
        for (std::size_t i = 0; i < peers_.hosts.size(); ++i)
        {
            hosts_.push_back(
                { .id = peers_.hosts[i]->as_host_id(),
                  .debug_mode = i < peers_.hosts_debug_mode.size() && peers_.hosts_debug_mode[i] });
        }
        host_replies_.resize(hosts_.size());
    }

    lockstep_coordinator::~lockstep_coordinator()
    {
        scope_.request_stop();
        stdexec::sync_wait(scope_.on_empty());
    }

    template<typename Reply, typename Wrap>
    void lockstep_coordinator::start(any_sender_of<Reply> sender, Wrap wrap)
    {
        scope_.spawn(
            std::move(sender) |
            stdexec::then([this, wrap](Reply reply) noexcept { post(wrap(result<Reply>{ std::move(reply) })); }) |
            stdexec::upon_error([this, wrap](error failure) noexcept
                                { post(wrap(result<Reply>{ std::unexpected{ std::move(failure) } })); }) |
            stdexec::upon_stopped([]() noexcept {}));
    }

    void lockstep_coordinator::post(arrival item)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            arrived_.push_back(std::move(item));
        }
        if (options_.wake)
        {
            options_.wake();
        }
    }

    // ---- Requests

    result<void> lockstep_coordinator::load(run_request request, const clock::time_point now)
    {
        if (request.hosts.size() != hosts_.size() || request.world.hosts.size() != hosts_.size())
        {
            return std::unexpected{ network::make_error(
                network::protocol_error_kind::invalid_value,
                std::format(
                    "the run has {} hosts and {} host setups, the session {} hosts",
                    request.world.hosts.size(),
                    request.hosts.size(),
                    hosts_.size())) };
        }
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            if (request.world.hosts[i].host_id != hosts_[i].id)
            {
                return std::unexpected{ network::make_error(
                    network::protocol_error_kind::invalid_value,
                    std::format(
                        "the run's host {} is '{}', the session's '{}'",
                        i,
                        request.world.hosts[i].host_id,
                        hosts_[i].id)) };
            }
            request.world.hosts[i].host_index = static_cast<std::uint8_t>(i);
            request.world.hosts[i].debug_mode = hosts_[i].debug_mode ? 1 : 0;
        }

        restart(now);
        world_.lost = false;
        for (peer_state& host : hosts_)
        {
            host.lost = false;
        }
        if (stream_ != nullptr)
        {
            stream_->begin_run();
        }
        phase_ = run_phase::loading_world;
        const std::uint64_t generation = generation_;
        start(
            peers_.world->load(request.world),
            [generation](result<protocol::world::load_reply> reply)
            { return arrival{ world_load_outcome{ generation, std::move(reply) } }; });
        run_ = std::move(request);
        log::get(logger_name)->info("lockstep: loading '{}' on the World '{}'", run_->world.scenario_name, world_.id);
        return {};
    }

    result<void> lockstep_coordinator::step(const protocol::world::step_request& request, const clock::time_point now)
    {
        if (flight_ && flight_->failed && flight_->request.step_index == request.step_index)
        {
            // The retry: what came late stays, unless it's the incomplete stream that failed
            const bool resend = !flight_->reply || *flight_->failed == lockstep_failure::stream_incomplete;
            flight_->failed.reset();
            world_.problem.reset();
            for (peer_state& host : hosts_)
            {
                if (host.problem == process_status::unresponsive)
                {
                    host.problem.reset();
                }
            }
            activity_ = now;
            if (resend)
            {
                flight_->reply.reset();
                log::get(logger_name)->info("lockstep: step {} sent again", request.step_index);
                send_step(now);
            }
            else
            {
                log::get(logger_name)
                    ->info("lockstep: step {} retried without sending: its result came late", request.step_index);
            }
            return {};
        }
        if (phase_ != run_phase::ready)
        {
            return std::unexpected{ make_error(
                generic_error_kind::logic_error,
                std::format(
                    "step {} can't be sent: {}",
                    request.step_index,
                    phase_ == run_phase::stepping ? "another step is in flight" :
                    phase_ == run_phase::faulted  ? "the run has faulted" :
                                                    "nothing is loaded")) };
        }
        flight_ = flight{ .request = request };
        phase_ = run_phase::stepping;
        request_sent_ = now;
        activity_ = now;
        {
            const std::scoped_lock lock{ mutex_ };
            world_status_.reset();
        }
        send_step(now);
        return {};
    }

    void lockstep_coordinator::send_step(const clock::time_point now)
    {
        flight_->attempt = ++attempts_;
        activity_ = std::max(activity_, now);
        const std::uint64_t generation = generation_;
        const std::uint64_t attempt = flight_->attempt;
        start(
            peers_.world->step(flight_->request),
            [generation, attempt](result<protocol::world::step_result> reply)
            { return arrival{ step_outcome{ generation, attempt, std::move(reply) } }; });
    }

    result<void> lockstep_coordinator::set_layers(const std::size_t host, std::vector<std::string> enabled)
    {
        if (host >= hosts_.size())
        {
            return std::unexpected{ network::make_error(
                network::protocol_error_kind::invalid_value,
                std::format("the run has {} hosts; there's no host {}", hosts_.size(), host)) };
        }
        if (run_ && host < run_->hosts.size())
        {
            run_->hosts[host].enabled_layers = enabled;
        }
        start(
            peers_.hosts[host]->layers({ .enabled_layers = std::move(enabled) }),
            [host](result<network::protocol::host::layers_reply> reply)
            { return arrival{ layers_outcome{ host, std::move(reply) } }; });
        return {};
    }

    void lockstep_coordinator::unload(const clock::time_point now)
    {
        const std::optional<std::uint64_t> failed_step =
            flight_ && flight_->failed ? std::optional{ flight_->request.step_index } : std::nullopt;
        restart(now);
        unloading_failed_step_ = failed_step;
        phase_ = run_phase::unloading;
        unload_problems_.clear();
        unloads_pending_ = 1 + hosts_.size();
        const std::uint64_t generation = generation_;
        const auto wrap = [generation](std::string process)
        {
            return [generation, process = std::move(process)]<typename Reply>(result<Reply> reply)
            { return arrival{ unload_outcome{ generation, process, status_of(reply) } }; };
        };
        start(peers_.world->unload(), wrap(world_.id));
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            start(peers_.hosts[i]->unload(), wrap(hosts_[i].id));
        }
        log::get(logger_name)->info("lockstep: unloading the run");
    }

    void lockstep_coordinator::restart(const clock::time_point now)
    {
        ++generation_;
        flight_.reset();
        unloading_failed_step_.reset();
        run_.reset();
        world_reply_.reset();
        host_replies_.assign(hosts_.size(), std::nullopt);
        host_loads_pending_ = 0;
        step_count_ = 0;
        request_sent_ = now;
        activity_ = now;
        world_.problem.reset();
        world_.problem_detail.clear();
        for (peer_state& host : hosts_)
        {
            host.problem.reset();
            host.problem_detail.clear();
        }
        const std::scoped_lock lock{ mutex_ };
        world_status_.reset();
    }

    // ---- Arrivals

    void lockstep_coordinator::report_world_status(const protocol::world_status& status)
    {
        const std::scoped_lock lock{ mutex_ };
        world_status_ = status;
        status_activity_ = clock::now();
    }

    void lockstep_coordinator::report_host_status(std::size_t)
    {
        const std::scoped_lock lock{ mutex_ };
        status_activity_ = clock::now();
    }

    void lockstep_coordinator::note_activity()
    {
        const std::scoped_lock lock{ mutex_ };
        status_activity_ = clock::now();
    }

    void lockstep_coordinator::report_world_liveliness(const bool alive)
    {
        post(liveliness_change{ .host = std::nullopt, .alive = alive });
    }

    void lockstep_coordinator::report_host_liveliness(const std::size_t host, const bool alive)
    {
        post(liveliness_change{ .host = host, .alive = alive });
    }

    std::vector<lockstep_event> lockstep_coordinator::update(const clock::time_point now)
    {
        // Until nothing is left: handling a reply sends requests, whose replies may come at once
        std::vector<lockstep_event> events;
        for (;;)
        {
            std::vector<arrival> arrived;
            {
                const std::scoped_lock lock{ mutex_ };
                arrived.swap(arrived_);
            }
            if (arrived.empty())
            {
                break;
            }
            for (arrival& item : arrived)
            {
                handle(std::move(item), now, events);
            }
        }
        check_flight(now, events);
        check_silence(now, events);
        return events;
    }

    void lockstep_coordinator::handle(arrival item, const clock::time_point now, std::vector<lockstep_event>& events)
    {
        std::visit(
            [&]<typename Item>(Item&& outcome)
            {
                if constexpr (std::same_as<Item, world_load_outcome>)
                {
                    handle_world_load(std::move(outcome), now, events);
                }
                else if constexpr (std::same_as<Item, host_load_outcome>)
                {
                    if (outcome.generation == generation_)
                    {
                        activity(now);
                    }
                    handle_host_load(std::move(outcome), events);
                }
                else if constexpr (std::same_as<Item, step_outcome>)
                {
                    handle_step(std::move(outcome), now, events);
                }
                else if constexpr (std::same_as<Item, unload_outcome>)
                {
                    if (outcome.generation != generation_ || phase_ != run_phase::unloading)
                    {
                        return;
                    }
                    if (!outcome.reply)
                    {
                        unload_problems_.push_back(
                            std::format("'{}' didn't unload: {}", outcome.process, outcome.reply.error().message));
                    }
                    if (--unloads_pending_ == 0)
                    {
                        phase_ = run_phase::idle;
                        for (const std::string& problem : unload_problems_)
                        {
                            log::get(logger_name)->warn("lockstep: {}", problem);
                        }
                        events.emplace_back(unload_finished{ std::move(unload_problems_) });
                        unload_problems_.clear();
                    }
                }
                else if constexpr (std::same_as<Item, layers_outcome>)
                {
                    layers_answered answered{ .host = hosts_[outcome.host].id };
                    if (!outcome.reply)
                    {
                        answered.message = outcome.reply.error().message;
                    }
                    else if (outcome.reply->status != network::protocol::reply_status::ok)
                    {
                        answered.message = "the host refused it";
                        answered.known = std::move(outcome.reply->known_layers);
                    }
                    else
                    {
                        answered.ok = true;
                        answered.known = std::move(outcome.reply->known_layers);
                    }
                    events.emplace_back(std::move(answered));
                }
                else
                {
                    handle_liveliness(outcome, events);
                }
            },
            std::move(item));
    }

    void lockstep_coordinator::handle_world_load(
        world_load_outcome outcome, const clock::time_point now, std::vector<lockstep_event>& events)
    {
        if (outcome.generation != generation_ || phase_ != run_phase::loading_world)
        {
            return;
        }
        activity(now);
        if (!outcome.reply)
        {
            fail_load(
                classify(outcome.reply.error()),
                std::format("the World '{}' didn't answer the load: {}", world_.id, outcome.reply.error().message),
                events);
            return;
        }
        world_reply_ = std::move(*outcome.reply);
        const protocol::world::load_reply& reply = *world_reply_;
        if (reply.status != protocol::world::load_status::ok)
        {
            fail_load(
                lockstep_failure::load_failed,
                std::format(
                    "the World '{}' refused the load ({}){}{}",
                    world_.id,
                    name_of(reply.status),
                    reply.message.empty() ? "" : ": ",
                    reply.message),
                events);
            return;
        }
        step_count_ = reply.step_count;

        // Every host with what the World gives it, in parallel (02 §7.2 rule 4)
        std::vector<protocol::host::load_request> requests;
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            const auto loaded = std::ranges::find(reply.hosts, hosts_[i].id, &protocol::world::loaded_host::host_id);
            if (loaded == reply.hosts.end())
            {
                fail_load(
                    lockstep_failure::protocol_error,
                    std::format("the World's load reply has nothing for the host '{}'", hosts_[i].id),
                    events);
                return;
            }
            protocol::host::load_request request = run_->hosts[i];
            request.world_id = world_.id;
            request.host_index = static_cast<std::uint8_t>(i);
            request.timestep_ns = run_->world.timestep_ns;
            request.step_count = reply.step_count;
            request.run_frame = reply.run_frame;
            request.vehicle_entity = loaded->vehicle_entity;
            request.initial_state = loaded->initial_state;
            requests.push_back(std::move(request));
        }
        phase_ = run_phase::loading_hosts;
        request_sent_ = now;
        host_loads_pending_ = hosts_.size();
        if (hosts_.empty())
        {
            finish_load(events);
            return;
        }
        const std::uint64_t generation = generation_;
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            start(
                peers_.hosts[i]->load(requests[i]),
                [generation, i](result<protocol::host::load_reply> reply)
                { return arrival{ host_load_outcome{ generation, i, std::move(reply) } }; });
        }
    }

    void lockstep_coordinator::handle_host_load(host_load_outcome outcome, std::vector<lockstep_event>& events)
    {
        if (outcome.generation != generation_ || phase_ != run_phase::loading_hosts)
        {
            return;
        }
        peer_state& host = hosts_[outcome.host];
        if (outcome.reply)
        {
            host_replies_[outcome.host] = std::move(*outcome.reply);
        }
        else
        {
            host.problem = process_status::faulted;
            host.problem_detail = std::format("didn't answer the load: {}", outcome.reply.error().message);
        }
        if (--host_loads_pending_ != 0)
        {
            return;
        }

        // Every host has answered: the first refusal, or the run is ready
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            if (!host_replies_[i])
            {
                fail_load(
                    lockstep_failure::request_failed,
                    std::format("the host '{}' {}", hosts_[i].id, hosts_[i].problem_detail),
                    events);
                return;
            }
            const protocol::host::load_reply& reply = *host_replies_[i];
            if (reply.status != protocol::host::load_status::ok)
            {
                fail_load(
                    lockstep_failure::load_failed,
                    std::format(
                        "the host '{}' refused the load ({}){}{}",
                        hosts_[i].id,
                        name_of(reply.status),
                        reply.message.empty() ? "" : ": ",
                        reply.message),
                    events);
                return;
            }
        }
        finish_load(events);
    }

    namespace
    {
        std::vector<load_problem> problems_of(
            const std::string& world_id,
            const std::optional<protocol::world::load_reply>& world,
            const std::vector<std::string>& host_ids,
            const std::vector<std::optional<protocol::host::load_reply>>& hosts)
        {
            std::vector<load_problem> problems;
            if (world)
            {
                for (const protocol::diagnostic& diagnostic : world->diagnostics)
                {
                    problems.push_back({ world_id, diagnostic });
                }
            }
            for (std::size_t i = 0; i < hosts.size(); ++i)
            {
                if (hosts[i])
                {
                    for (const protocol::diagnostic& diagnostic : hosts[i]->diagnostics)
                    {
                        problems.push_back({ host_ids[i], diagnostic });
                    }
                }
            }
            return problems;
        }
    } // namespace

    void lockstep_coordinator::finish_load(std::vector<lockstep_event>& events)
    {
        std::vector<std::string> ids;
        for (const peer_state& host : hosts_)
        {
            ids.push_back(host.id);
        }
        phase_ = run_phase::ready;
        load_finished finished{ .ok = true,
                                .step_count = step_count_,
                                .problems = problems_of(world_.id, world_reply_, ids, host_replies_),
                                .world = world_reply_,
                                .hosts = host_replies_ };
        log::get(logger_name)->info("lockstep: loaded, {} steps", step_count_);
        events.emplace_back(std::move(finished));
    }

    void lockstep_coordinator::fail_load(
        const lockstep_failure failure, std::string message, std::vector<lockstep_event>& events)
    {
        std::vector<std::string> ids;
        for (const peer_state& host : hosts_)
        {
            ids.push_back(host.id);
        }
        log::get(logger_name)->warn("lockstep: the load failed ({}): {}", to_string(failure), message);
        load_finished finished{ .ok = false,
                                .step_count = 0,
                                .failure = failure,
                                .message = std::move(message),
                                .problems = problems_of(world_.id, world_reply_, ids, host_replies_),
                                .world = world_reply_,
                                .hosts = host_replies_ };
        // What's still on its way belongs to a load that's over
        ++generation_;
        phase_ = run_phase::idle;
        events.emplace_back(std::move(finished));
    }

    void lockstep_coordinator::handle_step(
        step_outcome outcome, const clock::time_point now, std::vector<lockstep_event>& events)
    {
        if (outcome.generation != generation_ || !flight_ || flight_->reply)
        {
            return; // another run's, or the step has its reply (a resend's duplicate)
        }
        if (!outcome.reply)
        {
            if (outcome.attempt != flight_->attempt || flight_->failed)
            {
                return; // a query that was replaced, or a step already reported
            }
            const error& failure = outcome.reply.error();
            if (network::is_error(failure, network::network_error_kind::query_timeout) &&
                (world_.debug_mode || now - last_activity() < options_.communication_timeout))
            {
                // The backstop while the World is still at it: the World holds the query again (02 §7.1)
                log::get(logger_name)
                    ->info(
                        "lockstep: step {} reached its query timeout while the World works; sent again",
                        flight_->request.step_index);
                send_step(now);
                return;
            }
            const lockstep_failure kind = classify(failure);
            if (kind == lockstep_failure::world_silent)
            {
                world_.problem = process_status::unresponsive;
            }
            fail_step(
                kind, world_.id, std::format("step {}: {}", flight_->request.step_index, failure.message), events);
            return;
        }
        activity(now);
        protocol::world::step_result& reply = *outcome.reply;
        if (reply.step_index != flight_->request.step_index)
        {
            fail_step(
                lockstep_failure::protocol_error,
                world_.id,
                std::format("step {} was answered for step {}", flight_->request.step_index, reply.step_index),
                events);
            return;
        }
        using enum protocol::world::step_status;
        if (reply.status == ok || reply.status == end_of_data)
        {
            flight_->reply = std::move(reply);
            flight_->reply_at = now;
            if (flight_->failed == lockstep_failure::world_silent)
            {
                world_.problem.reset();
            }
            return;
        }

        const lockstep_failure failure = failure_of(reply.status);
        std::string process = reply.fault.host_id.empty() ? world_.id : reply.fault.host_id;
        if (peer_state* host = host_by_id(reply.fault.host_id))
        {
            host->problem =
                failure == lockstep_failure::host_unresponsive ? process_status::unresponsive : process_status::faulted;
            host->problem_detail = reply.fault.message;
        }
        else if (failure == lockstep_failure::world_fault || failure == lockstep_failure::data_error)
        {
            world_.problem = process_status::faulted;
            world_.problem_detail = reply.fault.message;
        }
        fail_step(
            failure,
            std::move(process),
            std::format(
                "step {}: {}{}{}",
                reply.step_index,
                name_of(reply.status),
                reply.fault.message.empty() ? "" : ": ",
                reply.fault.message),
            events);
    }

    void lockstep_coordinator::fail_step(
        const lockstep_failure failure, std::string process, std::string message, std::vector<lockstep_event>& events)
    {
        const bool fault = kind_of(failure) == avis::simulation::step_failure_kind::fault;
        std::optional<std::uint64_t> step;
        if (flight_)
        {
            if (flight_->failed && !fault)
            {
                return; // reported already; the retry decides
            }
            step = flight_->request.step_index;
        }
        log::get(logger_name)
            ->warn("lockstep: {} ({}): {}", process.empty() ? "the step" : process, to_string(failure), message);
        if (fault || !flight_)
        {
            phase_ = run_phase::faulted;
            flight_.reset();
            ++generation_; // nothing more of this run counts
        }
        else
        {
            flight_->failed = failure;
        }
        events.emplace_back(
            step_failed{
                .step = step, .failure = failure, .process = std::move(process), .message = std::move(message) });
    }

    void lockstep_coordinator::handle_liveliness(const liveliness_change change, std::vector<lockstep_event>& events)
    {
        peer_state& peer = change.host ? hosts_.at(*change.host) : world_;
        if (change.alive)
        {
            if (!peer.alive)
            {
                log::get(logger_name)->info("lockstep: '{}' is back{}", peer.id, peer.lost ? " (stale)" : "");
            }
            peer.alive = true;
            return;
        }
        if (!peer.alive)
        {
            return;
        }
        peer.alive = false;
        if (peer.debug_mode)
        {
            log::get(logger_name)->warn("lockstep: '{}' (debug mode) is gone, suspended? Waiting for it", peer.id);
            return;
        }
        peer.lost = true;
        const lockstep_failure failure = change.host ? lockstep_failure::host_lost : lockstep_failure::world_lost;
        const std::string message = std::format("'{}' is gone: its liveliness token went", peer.id);
        switch (phase_)
        {
        case run_phase::loading_world:
        case run_phase::loading_hosts:
            fail_load(failure, message, events);
            break;
        case run_phase::ready:
        case run_phase::stepping:
            fail_step(failure, peer.id, message, events);
            break;
        case run_phase::unloading:
            log::get(logger_name)->warn("lockstep: {}", message);
            if (unloading_failed_step_)
            {
                events.emplace_back(step_failed{ .step = unloading_failed_step_,
                                                 .failure = failure,
                                                 .process = peer.id,
                                                 .message = message });
                unloading_failed_step_.reset();
            }
            break;
        default:
            log::get(logger_name)->warn("lockstep: {}", message);
            break;
        }
    }

    // ---- Timers and the stream

    void lockstep_coordinator::check_flight(const clock::time_point now, std::vector<lockstep_event>& events)
    {
        if (phase_ != run_phase::stepping || !flight_ || !flight_->reply)
        {
            return;
        }
        commit_state state = commit_state::complete;
        if (stream_ != nullptr)
        {
            auto checked = stream_->check(*flight_->reply, flight_->reply_at, now);
            if (!checked)
            {
                fail_step(lockstep_failure::protocol_error, world_.id, checked.error().message, events);
                return;
            }
            state = *checked;
        }
        if (state == commit_state::waiting)
        {
            return;
        }
        if (state == commit_state::incomplete)
        {
            fail_step(
                lockstep_failure::stream_incomplete,
                {},
                std::format(
                    "step {}: the scene stream is incomplete: {}",
                    flight_->request.step_index,
                    stream_->describe_missing(*flight_->reply)),
                events);
            return;
        }
        const bool late = flight_->failed.has_value();
        step_completed completed{ .result = std::move(*flight_->reply), .late = late };
        flight_.reset();
        phase_ = run_phase::ready;
        world_.problem.reset();
        if (late)
        {
            log::get(logger_name)->info("lockstep: step {} completed late", completed.result.step_index);
        }
        events.emplace_back(std::move(completed));
    }

    void lockstep_coordinator::check_silence(const clock::time_point now, std::vector<lockstep_event>& events)
    {
        if (!world_waited_for() || world_.debug_mode)
        {
            return;
        }
        if (phase_ == run_phase::loading_hosts &&
            std::ranges::any_of(hosts_, [](const peer_state& host) { return host.debug_mode; }))
        {
            return; // a host in debug mode may sit at a breakpoint in its load
        }
        const auto silent = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_activity());
        if (silent < options_.communication_timeout)
        {
            return;
        }
        const std::string message = std::format("nothing from the World '{}' for {}", world_.id, seconds_text(silent));
        world_.problem = process_status::unresponsive;
        if (phase_ == run_phase::stepping)
        {
            fail_step(
                lockstep_failure::world_silent,
                world_.id,
                std::format("step {}: {}", flight_->request.step_index, message),
                events);
        }
        else
        {
            fail_load(lockstep_failure::world_silent, message, events);
        }
    }

    void lockstep_coordinator::activity(const clock::time_point now)
    {
        activity_ = std::max(activity_, now);
    }

    lockstep_coordinator::clock::time_point lockstep_coordinator::last_activity() const
    {
        clock::time_point last = activity_;
        {
            const std::scoped_lock lock{ mutex_ };
            last = std::max(last, status_activity_);
        }
        if (stream_ != nullptr)
        {
            last = std::max(last, stream_->last_arrival());
        }
        return last;
    }

    // A load, or a step without its reply that hasn't failed yet; once the reply is in, the stream's check times it
    bool lockstep_coordinator::world_waited_for() const noexcept
    {
        return phase_ == run_phase::loading_world || phase_ == run_phase::loading_hosts ||
               (phase_ == run_phase::stepping && flight_ && !flight_->reply && !flight_->failed);
    }

    lockstep_coordinator::peer_state* lockstep_coordinator::host_by_id(const std::string_view id)
    {
        const auto found = std::ranges::find(hosts_, id, &peer_state::id);
        return found == hosts_.end() || id.empty() ? nullptr : &*found;
    }

    std::optional<lockstep_coordinator::clock::time_point> lockstep_coordinator::next_due() const
    {
        const bool reply_waits = phase_ == run_phase::stepping && flight_ && flight_->reply && !flight_->failed;
        if (!reply_waits && (!world_waited_for() || world_.debug_mode))
        {
            return std::nullopt;
        }
        clock::time_point due = last_activity() + options_.communication_timeout;
        if (reply_waits)
        {
            due = std::max(due, flight_->reply_at + options_.communication_timeout);
        }
        const clock::time_point notice = request_sent_ + options_.long_step_notice;
        if (notice > clock::time_point{} && notice < due && phase_ == run_phase::stepping)
        {
            due = std::min(due, notice);
        }
        return due;
    }

    // ---- Status

    bool lockstep_coordinator::loaded() const noexcept
    {
        return phase_ == run_phase::ready || phase_ == run_phase::stepping || phase_ == run_phase::faulted;
    }

    std::optional<std::uint64_t> lockstep_coordinator::step_in_flight() const noexcept
    {
        return flight_ ? std::optional{ flight_->request.step_index } : std::nullopt;
    }

    std::string lockstep_coordinator::long_step_text(const clock::time_point now) const
    {
        const bool waiting = phase_ == run_phase::loading_world || phase_ == run_phase::loading_hosts ||
                             (phase_ == run_phase::stepping && flight_ && !flight_->failed);
        if (!waiting || now - request_sent_ < options_.long_step_notice)
        {
            return {};
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - request_sent_);
        std::optional<protocol::world_status> status;
        {
            const std::scoped_lock lock{ mutex_ };
            status = world_status_;
        }
        if (status && !status->waiting_for.empty())
        {
            const protocol::waiting_host& host = status->waiting_for.front();
            if (host.debug_mode != 0)
            {
                return std::format("Waiting for {} (debug mode), {}", host.host_id, seconds_text(elapsed));
            }
            return std::format("Waiting for {}: {}, {}", host.host_id, name_of(host.phase), seconds_text(elapsed));
        }
        if (status)
        {
            return std::format("World: {}, {}", name_of(status->phase), seconds_text(elapsed));
        }
        return std::format("Waiting for the World, {}", seconds_text(elapsed));
    }

    std::vector<process_state> lockstep_coordinator::statuses(const clock::time_point now) const
    {
        std::optional<protocol::world_status> status;
        {
            const std::scoped_lock lock{ mutex_ };
            status = world_status_;
        }
        const bool long_step = !long_step_text(now).empty();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - request_sent_);

        const auto base = [](const peer_state& peer) -> std::optional<process_state>
        {
            process_state state{ .id = peer.id, .debug_mode = peer.debug_mode };
            if (!peer.alive)
            {
                state.status = peer.debug_mode ? process_status::suspended : process_status::disconnected;
                return state;
            }
            if (peer.lost)
            {
                state.status = process_status::stale;
                return state;
            }
            if (peer.problem)
            {
                state.status = *peer.problem;
                state.detail = peer.problem_detail;
                return state;
            }
            return std::nullopt;
        };

        std::vector<process_state> states;
        if (auto settled = base(world_))
        {
            states.push_back(std::move(*settled));
        }
        else
        {
            process_state state{ .id = world_.id, .debug_mode = world_.debug_mode };
            if (phase_ == run_phase::loading_world)
            {
                state.status = process_status::loading;
            }
            else if (long_step && phase_ == run_phase::stepping)
            {
                state.status = process_status::busy;
                state.detail = std::format("{}, {}", status ? name_of(status->phase) : "step", seconds_text(elapsed));
            }
            states.push_back(std::move(state));
        }
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            const peer_state& host = hosts_[i];
            if (auto settled = base(host))
            {
                states.push_back(std::move(*settled));
                continue;
            }
            process_state state{ .id = host.id, .debug_mode = host.debug_mode };
            if (phase_ == run_phase::loading_hosts && !host_replies_[i])
            {
                state.status = process_status::loading;
            }
            else if (status && long_step && phase_ == run_phase::stepping)
            {
                const auto waited = std::ranges::find(status->waiting_for, host.id, &protocol::waiting_host::host_id);
                if (waited != status->waiting_for.end())
                {
                    state.status = process_status::waiting;
                    state.detail = std::format("{}, {}", name_of(waited->phase), seconds_text(elapsed));
                }
            }
            states.push_back(std::move(state));
        }
        return states;
    }
} // namespace avis::workbench::simulation
