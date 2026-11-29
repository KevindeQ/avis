#include "driver_host/step_executor.h"

#include "avis/log.h"

#include <exception>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace control = network::protocol::host;
        namespace wh = network::protocol::world_host;

        constexpr const char* no_phases = "this Driver Host can't run steps yet (task 20.6)";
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
        }
        queue_->post(
            [this, binding = std::move(binding), request = std::move(request), done = std::move(done)]() mutable
            {
                const auto log = log::get("driver_host");
                load_outcome outcome;
                try
                {
                    run_.reset(); // a reload is a fresh instance, and the old one is gone before
                    outcome = load_run(
                        binding,
                        std::move(request),
                        { .session = session_,
                          .models = options_.models,
                          .output = options_.output,
                          .tiles = options_.tiles,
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

    void step_executor::advance(const wh::advance_request request, advance_completion done)
    {
        begin(wh::host_phase::advance);
        queue_->post(
            [this, step = request.step_index, done = std::move(done)]() mutable
            {
                end();
                done({ .step_index = step, .status = wh::phase_status::host_fault, .fault_message = no_phases });
            });
    }

    void step_executor::observe(const wh::observe_request request, observe_completion done)
    {
        begin(wh::host_phase::observe);
        queue_->post(
            [this, step = request.step_index, done = std::move(done)]() mutable
            {
                end();
                done({ .step_index = step, .status = wh::phase_status::host_fault, .fault_message = no_phases });
            });
    }

    void step_executor::replay(wh::host_phase, std::uint64_t, completion done)
    {
        queue_->post([done = std::move(done)]() mutable { done(); });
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
        const std::scoped_lock lock{ mutex_ };
        enabled_layers_ = std::move(enabled);
        return {}; // the layers the model has used are the belief publisher's to know (task 20.7)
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
