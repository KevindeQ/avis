#include "driver_host/step_executor.h"

#include "driver_host/model_conversions.h"
#include "driver_host/sample_decoding.h"

#include "avis/log.h"
#include "avis/network/protocol/world_host/vehicle_report.h"

#include <exception>
#include <format>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace control = network::protocol::host;
        namespace wh = network::protocol::world_host;

        constexpr const char* no_run = "no run is loaded";

        std::uint64_t microseconds_since(const std::chrono::steady_clock::time_point start) noexcept
        {
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start)
                    .count());
        }

        std::unexpected<error>
            invalid_output(const loaded_run& run, const std::string_view call, const std::string_view why)
        {
            return std::unexpected{ make_error(
                generic_error_kind::logic_error,
                std::format("the model '{}' failed in {}: {}", run.setup.model.name, call, why)) };
        }

        // The host's own exceptions (out of memory, mostly)
        template<typename Work>
        std::invoke_result_t<Work> guarded(Work&& work)
        {
            try
            {
                return std::forward<Work>(work)();
            }
            catch (...)
            {
                return std::unexpected{ make_error(std::current_exception()) };
            }
        }
    } // namespace

    result<std::unique_ptr<step_executor>>
        step_executor::start(network::session& session, threading::thread_pool& pool, step_executor_options options)
    {
        std::unique_ptr<step_executor> executor{ new step_executor{ session, options } };
        auto queue = application::work_queue::start(pool, "step_executor", "driver_host");
        if (!queue)
        {
            return std::unexpected{ std::move(queue).error() };
        }
        executor->queue_ = std::move(*queue);
        return executor;
    }

    step_executor::step_executor(network::session& session, const step_executor_options options) :
        session_{ &session },
        options_{ options }
    {
        if (options_.models == nullptr)
        {
            options_.models = &model::built_in_models();
        }
    }

    step_executor::~step_executor()
    {
        stop_.request_stop();
        if (queue_)
        {
            queue_->run([this] { run_.reset(); }); // the model is destroyed where it was called
            queue_->stop();
        }
    }

    void step_executor::begin(const wh::host_phase phase)
    {
        const std::scoped_lock lock{ mutex_ };
        phase_ = phase;
        phase_start_ = clock::now();
        phase_duration_.reset();
    }

    void step_executor::end()
    {
        const std::scoped_lock lock{ mutex_ };
        phase_duration_ = clock::now() - phase_start_;
    }

    void step_executor::load(run_binding binding, control::load_request request, load_completion done)
    {
        begin(wh::host_phase::loading);
        {
            const std::scoped_lock lock{ mutex_ };
            enabled_layers_ = request.enabled_layers;
            timings_ = {};
        }
        queue_->post(
            [this, binding = std::move(binding), request = std::move(request), done = std::move(done)]() mutable
            {
                const auto log = log::get("driver_host");
                load_outcome outcome;
                try
                {
                    if (options_.hashes != nullptr)
                    {
                        options_.hashes->begin_run();
                    }
                    run_.reset(); // a reload is a fresh instance, and the old one is gone before
                    outcome = load_run(
                        binding,
                        std::move(request),
                        { .session = session_,
                          .models = options_.models,
                          .output = options_.output,
                          .tiles = options_.tiles,
                          .calls = options_.calls,
                          .enabled_layers = enabled_layers(),
                          .suggested_thread_count = options_.suggested_thread_count,
                          .stop = stop_.get_token() });
                }
                catch (...)
                {
                    outcome.run.reset();
                    outcome.reply = { .status = control::load_status::load_failed,
                                      .message = make_error(std::current_exception()).message };
                }
                run_ = std::move(outcome.run);
                if (run_)
                {
                    log->info(
                        "loaded '{}' for {} with {} sensors",
                        run_->setup.model.name,
                        run_->binding.host_id,
                        run_->sensors.size());
                }
                else
                {
                    log->error("the load failed: {}", outcome.reply.message);
                }
                end();
                done(std::move(outcome.reply));
            });
    }

    // ---- The phases (02a §3.2, §3.3)

    void step_executor::advance(const wh::advance_request request, advance_completion done)
    {
        begin(wh::host_phase::advance);
        queue_->post(
            [this, request, done = std::move(done)]() mutable
            {
                wh::advance_reply reply = run_advance(request);
                account(reply);
                end();
                done(std::move(reply));
            });
    }

    void step_executor::observe(wh::observe_request request, observe_completion done)
    {
        begin(wh::host_phase::observe);
        queue_->post(
            [this, request = std::move(request), done = std::move(done)]() mutable
            {
                if (options_.observe_delay.count() > 0)
                {
                    std::this_thread::sleep_for(options_.observe_delay);
                }
                wh::observe_reply reply = run_observe(request);
                account(reply);
                end();
                done(std::move(reply));
            });
    }

    template<typename Reply>
    void step_executor::account(const Reply& reply)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            for (const protocol::phase_timing& timing : reply.timings)
            {
                timings_.phases[timing.name] += timing.microseconds;
            }
            timings_.requests += reply.request_count;
            if constexpr (std::is_same_v<Reply, wh::observe_reply>)
            {
                timings_.steps += reply.status == wh::phase_status::ok ? 1 : 0;
            }
        }
        // A phase that the host's end interrupts ends by chance
        if (options_.hashes == nullptr || stop_.stop_requested())
        {
            return;
        }
        const auto written = guarded(
            [&]() -> result<void>
            {
                options_.hashes->reply(reply);
                return {};
            });
        if (!written)
        {
            log::get("driver_host")
                ->error("step {} isn't in the hashes: {}", reply.step_index, written.error().message);
        }
    }

    wh::advance_reply step_executor::run_advance(const wh::advance_request& request)
    {
        wh::advance_reply reply{ .step_index = request.step_index };
        if (!run_)
        {
            reply.status = wh::phase_status::host_fault;
            reply.fault_message = no_run;
            return reply;
        }
        run_->published.clear();
        run_->model->client().begin_phase(request.step_index);
        const auto start = clock::now();
        auto state = guarded([&] { return advance_model(request); });
        reply.timings.push_back({ "advance", microseconds_since(start) });
        reply.request_count = run_->model->client().request_count();
        if (!state)
        {
            reply.status = wh::phase_status::host_fault;
            reply.fault_message = std::move(state).error().message;
            return reply;
        }
        run_->last_state = *state;
        reply.vehicle_state = std::move(*state);
        return reply;
    }

    result<protocol::vehicle_state> step_executor::advance_model(const wh::advance_request& request)
    {
        options_.output.steps->enable_layers(enabled_layers());
        const auto state = run_->model->advance(
            { .step_index = request.step_index,
              .time_ns = request.simulation_time_ns,
              .delta_time_ns = request.delta_time_ns });
        if (!state)
        {
            return std::unexpected{ state.error() };
        }
        // As it leaves the process: a steering angle may be finite in double precision only
        protocol::vehicle_state report = to_protocol(*state);
        const auto violation = wh::check_vehicle_report(
            report,
            { .step_index = request.step_index,
              .simulation_time_ns = request.simulation_time_ns,
              .delta_time_ns = request.delta_time_ns,
              .previous = run_->last_state });
        if (violation)
        {
            return invalid_output(*run_, "advance", *violation);
        }
        return report;
    }

    wh::observe_reply step_executor::run_observe(const wh::observe_request& request)
    {
        wh::observe_reply reply{ .step_index = request.step_index };
        if (!run_)
        {
            reply.status = wh::phase_status::host_fault;
            reply.fault_message = no_run;
            return reply;
        }
        run_->model->client().begin_phase(request.step_index);
        reply.stream_first = run_->next_sequence;
        const auto done = guarded(
            [&]() -> result<void>
            {
                if (auto observed = observe_model(request, reply.timings); !observed)
                {
                    return observed;
                }
                return publish(request.step_index, reply.timings);
            });
        reply.stream_end = run_->next_sequence;
        reply.request_count = run_->model->client().request_count();
        if (!done)
        {
            reply.status = wh::phase_status::host_fault;
            reply.fault_message = done.error().message;
        }
        return reply;
    }

    result<void> step_executor::observe_model(const wh::observe_request& request, protocol::phase_timings& timings)
    {
        const auto samples_start = clock::now();
        const auto received = run_->samples->wait_for(request.sensor_ranges, stop_.get_token());
        if (!received)
        {
            return std::unexpected{ received.error() };
        }
        if (options_.hashes != nullptr)
        {
            options_.hashes->samples(request.step_index, *received, run_->sensors);
        }
        const auto decoded = decode_samples(
            *received, run_->subscriptions, run_->sensors, request.step_index, request.simulation_time_ns);
        if (!decoded)
        {
            return std::unexpected{ decoded.error() };
        }
        std::vector<model::sensor_sample_view> samples;
        samples.reserve(decoded->size());
        for (const decoded_sample& sample : *decoded)
        {
            samples.push_back(view_of(sample, run_->sensors[sample.sensor].name));
        }
        std::vector<model::contact> contacts;
        contacts.reserve(request.contacts.size());
        for (const wh::contact& contact : request.contacts)
        {
            contacts.push_back(from_protocol(contact));
        }
        timings.push_back({ "samples", microseconds_since(samples_start) });

        const auto observe_start = clock::now();
        auto observed = run_->model->observe(
            { .step_index = request.step_index,
              .time_ns = request.simulation_time_ns,
              .samples = samples,
              .contacts = contacts,
              .on_drivable = request.on_drivable });
        timings.push_back({ "observe", microseconds_since(observe_start) });
        return observed;
    }

    result<void> step_executor::publish(const std::uint64_t step, protocol::phase_timings& timings)
    {
        begin(wh::host_phase::publishing);
        const auto start = clock::now();
        auto frames = options_.output.steps->finish_step(step, run_->next_sequence);
        if (!frames)
        {
            return invalid_output(*run_, "observe", frames.error().message);
        }
        run_->published = std::move(*frames);
        run_->published_step = step;
        run_->next_sequence += run_->published.size();
        if (options_.hashes != nullptr)
        {
            options_.hashes->stream(step, run_->published);
        }
        run_->stream->publish(run_->published);
        {
            const std::scoped_lock lock{ mutex_ };
            timings_.stream_messages += run_->published.size();
            for (const stream_frame& message : run_->published)
            {
                timings_.stream_bytes += message.frame.size();
            }
        }
        timings.push_back({ "publishing", microseconds_since(start) });
        return {};
    }

    void step_executor::replay(const wh::host_phase phase, const std::uint64_t step, completion done)
    {
        queue_->post(
            [this, phase, step, done = std::move(done)]() mutable
            {
                // advance publishes nothing
                if (run_ && phase == wh::host_phase::observe && step == run_->published_step)
                {
                    begin(wh::host_phase::publishing);
                    run_->stream->publish(run_->published);
                    end();
                }
                done();
            });
    }

    void step_executor::unload(completion done)
    {
        queue_->post(
            [this, done = std::move(done)]() mutable
            {
                run_.reset();
                done();
            });
    }

    std::vector<std::string> step_executor::set_layers(std::vector<std::string> enabled)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            enabled_layers_ = std::move(enabled);
        }
        return options_.output.steps->known_layers();
    }

    std::vector<std::string> step_executor::enabled_layers() const
    {
        const std::scoped_lock lock{ mutex_ };
        return enabled_layers_;
    }

    run_timings step_executor::timings() const
    {
        const std::scoped_lock lock{ mutex_ };
        return timings_;
    }

    run_progress step_executor::progress() const
    {
        const std::scoped_lock lock{ mutex_ };
        const clock::duration elapsed = phase_duration_.value_or(clock::now() - phase_start_);
        return { .phase = phase_,
                 .phase_elapsed_ms = static_cast<std::uint32_t>(
                     std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()) };
    }
} // namespace avis::driver_host
