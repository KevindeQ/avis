#include "stepper/stepper_run.h"

#include "simulation/lockstep_status.h"
#include "simulation/open_run_provider.h"
#include "simulation/scene_applier.h"
#include "simulation/sensor_observer.h"
#include "stepper/stepper_session.h"

#include "avis/log.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/scene.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/simulation/tick_controller.h"
#include "avis/threading/parallel_helpers.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <format>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace avis::stepper
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace sim = avis::simulation;
        namespace wsim = workbench::simulation;
        using clock = std::chrono::steady_clock;

        constexpr const char* logger_name = "stepper";

        // How long the loop sleeps at most without news: a safety net, since the run wakes it
        constexpr std::chrono::milliseconds idle_wait{ 100 };

        // In stream_channel's order, as scene_message's alternatives
        constexpr std::array<std::string_view, 8> channel_names{ "entity",     "tiles",    "transform", "vehicle",
                                                                 "properties", "geometry", "event",     "objects" };

        // The timeline event kinds of 02 §6.8 are the marker kinds' first eleven, in the same order (as the Workbench's
        // simulation thread maps them)
        sim::marker marker_of(const protocol::timeline_event_entry& event, const sim::step_index step)
        {
            static_assert(
                static_cast<std::size_t>(protocol::timeline_event_kind::model_event) ==
                static_cast<std::size_t>(sim::marker_kind::model_event));
            return { .kind = static_cast<sim::marker_kind>(event.kind),
                     .host_id = event.host_id,
                     .name = event.name,
                     .message = event.message,
                     .step = step };
        }

        // The load's message and its error diagnostics, a line each
        std::string load_message(const wsim::load_finished& finished)
        {
            std::string text = finished.message;
            for (const wsim::load_problem& problem : finished.problems)
            {
                if (problem.diagnostic.severity == protocol::severity::error)
                {
                    text += std::format(
                        "\n{}: {}{}",
                        problem.process,
                        problem.diagnostic.path.empty() ? "" : problem.diagnostic.path + ": ",
                        problem.diagnostic.message);
                }
            }
            return text;
        }

        // The loop of run_steps: the tick controller's actions carried out through the run
        class stepper_loop
        {
        public:
            stepper_loop(const run_options& options, std::vector<std::string> host_ids) :
                options_{ options },
                host_ids_{ std::move(host_ids) },
                controller_{ options.until_marker.value_or(sim::pause_set{}), sim::time_scale::max() }
            {}

            void wake()
            {
                {
                    const std::scoped_lock lock{ mutex_ };
                    woken_ = true;
                }
                woken_changed_.notify_all();
            }

            // The sensor observer's committed samples, during commit()
            void sample(const wsim::committed_sample& committed)
            {
                if (!committing_ || (options_.hashes == nullptr && options_.timings == nullptr))
                {
                    return;
                }
                const std::string name = std::format("{}/{}", host_name(committed.host), committed.sensor);
                if (options_.hashes != nullptr)
                {
                    options_.hashes->sample(*committing_, name, committed.sequence, committed.frame_hash);
                }
                if (options_.timings != nullptr)
                {
                    options_.timings->sample(name, committed.frame_size);
                }
            }

            run_outcome run(wsim::lockstep_run& run)
            {
                run_ = &run;
                const auto log = log::get(logger_name);
                carry_out(controller_.start({}, run.delta_time(), clock::now()), "start");
                while (!done())
                {
                    wait();
                    const clock::time_point now = clock::now();
                    for (wsim::lockstep_event& event : run.update(now))
                    {
                        std::visit([&](auto& value) { handle(value, now); }, event);
                    }
                    if (!finished_)
                    {
                        carry_out(controller_.update(now), "update");
                    }
                    if (finished_ && !unload_sent_ && !unloaded_)
                    {
                        stop(now);
                    }
                    if (finished_ && !unloaded_ && !unload_deadline_)
                    {
                        unload_deadline_ = now + options_.unload_timeout;
                    }
                }
                if (!unloaded_ && unload_sent_)
                {
                    log->warn("stepper: the unload didn't finish within {} ms", options_.unload_timeout.count());
                }
                return outcome_;
            }

        private:
            bool done() const
            {
                return finished_ &&
                       (unloaded_ || !unload_sent_ || (unload_deadline_ && clock::now() >= *unload_deadline_));
            }

            void wait()
            {
                const clock::time_point now = clock::now();
                clock::time_point until = now + idle_wait;
                if (const auto due = run_->next_due())
                {
                    until = std::min(until, *due);
                }
                if (wake_at_)
                {
                    until = std::min(until, *wake_at_);
                }
                if (unload_deadline_)
                {
                    until = std::min(until, *unload_deadline_);
                }
                std::unique_lock lock{ mutex_ };
                woken_changed_.wait_until(lock, until, [&] { return woken_; });
                woken_ = false;
            }

            std::string host_name(const std::size_t host) const
            {
                return host < host_ids_.size() ? host_ids_[host] : std::format("host {}", host);
            }

            std::string source_name(const std::size_t source) const
            {
                return source == 0 ? std::string{ "world" } : host_name(source - 1);
            }

            void finish(const exit_code code, std::string message)
            {
                if (finished_)
                {
                    return;
                }
                finished_ = true;
                outcome_.code = code;
                outcome_.message = std::move(message);
            }

            // Stops the clock, which sends the unload
            void stop(const clock::time_point now)
            {
                if (controller_.state() == sim::clock_state::stopped)
                {
                    return;
                }
                if (auto stopped = controller_.stop(now))
                {
                    stopped->send_step.reset();
                    carry_out(*stopped, "stop");
                }
            }

            void carry_out(const result<sim::tick_actions>& actions, const std::string_view what)
            {
                if (!actions)
                {
                    log::get(logger_name)->warn("stepper: {} refused: {}", what, actions.error().message);
                    return;
                }
                carry_out(*actions);
            }

            void carry_out(const sim::tick_actions& actions)
            {
                const clock::time_point now = clock::now();
                wake_at_ = actions.wake_at;
                if (actions.send_load)
                {
                    if (const result<void> sent = run_->load(now); !sent)
                    {
                        finish(exit_code::load_refused, std::format("the load couldn't be sent: {}", sent.error()));
                    }
                }
                if (actions.send_unload && !unload_sent_)
                {
                    unload_sent_ = true;
                    run_->unload(now);
                }
                if (actions.send_step && !finished_)
                {
                    const sim::send_step_action& step = *actions.send_step;
                    const protocol::world::step_request request{ .step_index = step.step,
                                                                 .simulation_time_ns = step.simulation_time.count(),
                                                                 .delta_time_ns = step.delta_time.count() };
                    step_sent_ = now;
                    if (!first_step_sent_)
                    {
                        first_step_sent_ = now;
                    }
                    if (const result<void> sent = run_->step(request, now); !sent)
                    {
                        finish(
                            exit_code::lockstep_failure,
                            std::format("step {} couldn't be sent: {}", step.step, sent.error()));
                    }
                }
            }

            void handle(wsim::load_finished& finished, const clock::time_point now)
            {
                const auto log = log::get(logger_name);
                for (const wsim::load_problem& problem : finished.problems)
                {
                    log->info(
                        "load: {}: {}{}",
                        problem.process,
                        problem.diagnostic.path.empty() ? "" : problem.diagnostic.path + ": ",
                        problem.diagnostic.message);
                }
                if (!finished.ok)
                {
                    finish(exit_code::load_refused, load_message(finished));
                    carry_out(controller_.load_completed(false, 0, now), "load completed");
                    return;
                }

                wsim::run_description description{ .mesh_files = run_->mesh_files() };
                if (finished.world)
                {
                    for (std::size_t index = 0; index < finished.world->hosts.size(); ++index)
                    {
                        description.hosts.push_back(
                            { .id = finished.world->hosts[index].host_id,
                              .index = static_cast<std::uint8_t>(index),
                              .vehicle = finished.world->hosts[index].vehicle_entity });
                    }
                }
                applier_.begin_run(scene_, std::move(description));
                if (wsim::sensor_observer* observer = run_->observer())
                {
                    // Every lidar is observed: its samples hold each commit and are hashed
                    observer->begin_run(scene_);
                    for (std::size_t host = 0; host < finished.hosts.size() && host < observer->host_count(); ++host)
                    {
                        if (!finished.hosts[host])
                        {
                            continue;
                        }
                        if (const result<void> set = observer->set_sensors(host, finished.hosts[host]->sensors); !set)
                        {
                            log->warn("stepper: the sensors of {} can't be observed: {}", host_name(host), set.error());
                        }
                    }
                    for (const wsim::observed_lidar& lidar : observer->lidars())
                    {
                        observer->show(scene_, lidar.host, lidar.name, true, 0);
                    }
                }
                if (options_.hashes != nullptr)
                {
                    options_.hashes->begin_run();
                }
                if (options_.timings != nullptr)
                {
                    options_.timings->begin_run();
                }
                log->info("stepper: loaded, {} steps", finished.step_count);
                carry_out(controller_.load_completed(true, finished.step_count, now), "load completed");
            }

            void handle(wsim::step_completed& completed, const clock::time_point now)
            {
                const protocol::world::step_result& step = completed.result;
                const sim::step_index k = step.step_index;
                if (finished_ || controller_.in_flight_step() != k)
                {
                    return; // after the stop, or a late commit the stepper doesn't wait for
                }
                auto messages = run_->take(step);
                if (!messages)
                {
                    finish(exit_code::lockstep_failure, std::format("step {}: {}", k, messages.error().message));
                    return;
                }
                if (options_.timings != nullptr)
                {
                    for (const wsim::stream_message& message : *messages)
                    {
                        options_.timings->stream(source_name(message.source), message.frame_size);
                    }
                }
                if (options_.hashes != nullptr)
                {
                    for (const wsim::stream_message& message : *messages)
                    {
                        const std::string name =
                            message.message.index() == channel_names.size() - 1 ?
                                std::format(
                                    "{}/objects/{}", source_name(message.source), host_name(message.objects_of)) :
                                std::format(
                                    "{}/{}", source_name(message.source), channel_names[message.message.index()]);
                        options_.hashes->stream(k, name, message.sequence, message.frame_hash);
                    }
                }

                // 03 §4.3: the messages, then the observed samples
                const auto log = log::get(logger_name);
                wsim::applied_step applied =
                    applier_.apply(scene_, std::move(*messages), k, sim::time_of_step(k, run_->delta_time()));
                for (const error& problem : applied.problems)
                {
                    log->warn("stepper: step {}: {}", k, problem.message);
                }
                if (wsim::sensor_observer* observer = run_->observer())
                {
                    committing_ = k;
                    for (const error& problem : observer->apply(scene_, step))
                    {
                        log->warn("stepper: {}", problem.message);
                    }
                    committing_.reset();
                    observer->apply_objects(scene_, applied.objects);
                }
                scene_.update_world_transforms();
                if (options_.hashes != nullptr)
                {
                    options_.hashes->committed(step);
                }
                if (options_.timings != nullptr)
                {
                    options_.timings->committed(
                        step,
                        step_sent_ ? std::chrono::duration_cast<std::chrono::microseconds>(now - *step_sent_) :
                                     std::chrono::microseconds{ 0 });
                }
                if (first_step_sent_)
                {
                    outcome_.stepping_time = now - *first_step_sent_;
                }

                std::vector<sim::marker> markers;
                for (const wsim::committed_event& event : applied.events)
                {
                    markers.push_back(marker_of(event.event, k));
                    const sim::marker& marker = markers.back();
                    log::get(logger_name)
                        ->debug(
                            "stepper: step {}: a {} marker{}{}{}",
                            k,
                            sim::to_string(marker.kind),
                            marker.host_id.empty() ? "" : std::format(" for {}", marker.host_id),
                            marker.name.empty() ? "" : std::format(" ({})", marker.name),
                            marker.message.empty() ? "" : std::format(": {}", marker.message));
                }
                ++outcome_.committed;
                outcome_.last_step = k;

                const bool end = step.status == protocol::world::step_status::end_of_data;
                result<sim::tick_actions> actions =
                    end ? controller_.end_of_data(k, now, markers) : controller_.step_committed(k, now, markers);
                if (!actions)
                {
                    finish(exit_code::lockstep_failure, std::format("step {}: {}", k, actions.error().message));
                    return;
                }
                if (end)
                {
                    finish(exit_code::ok, std::format("the end of data at step {}", k));
                }
                else if (
                    const auto& reason = controller_.pause_reason(); controller_.state() == sim::clock_state::paused &&
                                                                     reason &&
                                                                     reason->cause == sim::pause_cause::marker)
                {
                    outcome_.marker = options_.until_marker ? options_.until_marker->matches(markers) : std::nullopt;
                    finish(exit_code::ok, std::format("a {} marker at step {}", reason->marker_kind, k));
                }
                else if (options_.steps && outcome_.committed >= *options_.steps)
                {
                    finish(exit_code::ok, std::format("{} steps committed", outcome_.committed));
                }
                if (finished_)
                {
                    actions->send_step.reset();
                }
                carry_out(*actions);
            }

            void handle(const wsim::step_failed& failed, const clock::time_point now)
            {
                const sim::step_failure_kind kind = wsim::kind_of(failed.failure);
                // A fault reported after a failure of the same step replaces it, as in the coordinator: a lost World's
                // step query fails with no reply at the moment its token goes (world_lost)
                const bool replaces = finished_ && failure_ended_ && kind == sim::step_failure_kind::fault &&
                                      outcome_.code == exit_code::lockstep_failure;
                if (finished_ && !replaces)
                {
                    return;
                }
                // The coordinator's messages often start with the step and the status, which this line has already
                std::string_view detail = failed.message;
                if (failed.step)
                {
                    const std::string step_prefix = std::format("step {}: ", *failed.step);
                    if (detail.starts_with(step_prefix))
                    {
                        detail.remove_prefix(step_prefix.size());
                    }
                }
                const std::string failure_prefix = std::format("{}: ", wsim::to_string(failed.failure));
                if (detail.starts_with(failure_prefix))
                {
                    detail.remove_prefix(failure_prefix.size());
                }
                std::string message = std::format(
                    "{}{}{}: {}",
                    failed.step ? std::format("step {}: ", *failed.step) : std::string{},
                    failed.process.empty() ? "" : failed.process + ": ",
                    wsim::to_string(failed.failure),
                    detail);
                if (replaces)
                {
                    outcome_.code = exit_code::fault;
                    outcome_.message = std::move(message);
                    return;
                }
                failure_ended_ = true;
                finish(kind == sim::step_failure_kind::fault ? exit_code::fault : exit_code::lockstep_failure, message);
                carry_out(controller_.step_failed(kind, std::move(message), now), "step failed");
            }

            void handle(const wsim::unload_finished& unloaded, const clock::time_point /*now*/)
            {
                for (const std::string& problem : unloaded.problems)
                {
                    log::get(logger_name)->warn("stepper: unload: {}", problem);
                }
                unloaded_ = true;
            }

            void handle(const wsim::layers_answered& /*answer*/, const clock::time_point /*now*/) {}

            const run_options& options_;
            std::vector<std::string> host_ids_;
            sim::tick_controller controller_;
            wsim::lockstep_run* run_ = nullptr;
            scene::asset_cache assets_;
            scene::scene scene_{ assets_ };
            wsim::scene_applier applier_;

            std::mutex mutex_;
            std::condition_variable woken_changed_;
            bool woken_ = false; // guarded by mutex_

            std::optional<clock::time_point> wake_at_;
            std::optional<clock::time_point> step_sent_; // the last step request's send
            std::optional<clock::time_point> first_step_sent_;
            std::optional<sim::step_index> committing_; // the step whose samples observer->apply() reports
            bool finished_ = false;
            bool failure_ended_ = false; // finished by a step failure
            bool unload_sent_ = false;
            bool unloaded_ = false;
            std::optional<clock::time_point> unload_deadline_;
            run_outcome outcome_;
        };

        run_outcome failed(const exit_code code, std::string message)
        {
            return { .code = code, .message = std::move(message) };
        }
    } // namespace

    run_outcome run_steps(network::session& session, wsim::network_run_settings settings, const run_options& options)
    {
        std::vector<std::string> host_ids;
        for (const auto& host : settings.peers.hosts)
        {
            host_ids.push_back(host->as_host_id());
        }
        stepper_loop loop{ options, std::move(host_ids) };
        settings.sample_committed = [&loop](const wsim::committed_sample& committed) { loop.sample(committed); };
        auto run = wsim::network_run::create(session, std::move(settings), [&loop] { loop.wake(); });
        if (!run)
        {
            return failed(exit_code::startup, std::format("the run couldn't be set up: {}", run.error().message));
        }
        return loop.run(**run);
    }

    run_outcome run_stepper(const command_line_options& options, const stepper_configuration& configuration)
    {
        const auto log = log::get(logger_name);

        // The run files, which must be free of local errors (as Start requires)
        auto loaded = threading::sync_wait_result(sim::load_run(options.scenario));
        if (!loaded)
        {
            return failed(
                exit_code::startup, std::format("the run files couldn't be read: {}", loaded.error().message));
        }
        std::vector<sim::diagnostic> problems = loaded->diagnostics;
        for (sim::diagnostic& problem : sim::validate_local(*loaded))
        {
            if (!std::ranges::contains(problems, problem))
            {
                problems.push_back(std::move(problem));
            }
        }
        std::string errors;
        for (const sim::diagnostic& problem : problems)
        {
            if (problem.severity == sim::diagnostic_severity::error)
            {
                errors += std::format("\n  {}: {}", problem.path, problem.message);
            }
        }
        if (!errors.empty())
        {
            return failed(exit_code::startup, std::format("the run files have errors:{}", errors));
        }
        const sim::scenario& scenario = *loaded->scenario_file.parsed.value;

        std::unique_ptr<record_hashes> hashes;
        if (options.record_hashes)
        {
            auto created = record_hashes::create(*options.record_hashes);
            if (!created)
            {
                return failed(exit_code::startup, created.error().message);
            }
            hashes = std::move(*created);
        }
        std::unique_ptr<record_timings> timings;
        if (options.record_timings)
        {
            auto created = record_timings::create(*options.record_timings);
            if (!created)
            {
                return failed(exit_code::startup, created.error().message);
            }
            timings = std::move(*created);
        }

        // The World and the hosts, bound as the Workbench binds them
        network::session_configuration network = configuration.zenoh;
        network.connect.insert(network.connect.end(), options.connect.begin(), options.connect.end());
        auto session = stepper_session::open(std::move(network));
        if (!session)
        {
            return failed(exit_code::startup, session.error().message);
        }
        binding_request request{ .world = options.world,
                                 .processes = options.hosts,
                                 .timeout = configuration.lockstep.bind_timeout };
        for (const sim::host_entry& host : scenario.hosts)
        {
            request.scenario_hosts.push_back(host.id);
        }
        auto bound = (*session)->bind(request);
        if (!bound)
        {
            return failed(exit_code::not_bound, bound.error().message);
        }
        log->info(
            "stepper: bound the World '{}' and {} host(s)", bound->world->description.world_id, bound->hosts.size());

        auto settings = wsim::open_run_provider::make_settings(
            *loaded, *bound, { .communication = configuration.lockstep.communication_timeout });
        if (!settings)
        {
            return failed(exit_code::startup, settings.error().message);
        }
        const std::shared_ptr<network::session> network_session = (*session)->session();
        if (network_session == nullptr)
        {
            return failed(exit_code::startup, "the network session isn't open");
        }
        return run_steps(
            *network_session,
            std::move(*settings),
            { .steps = options.steps,
              .until_marker = options.until_marker,
              .unload_timeout = configuration.lockstep.unload_timeout,
              .hashes = hashes.get(),
              .timings = timings.get() });
    }
} // namespace avis::stepper
