#include "world/fake_host_channel.h"

#include <thread>

namespace avis::tests
{
    namespace
    {
        namespace wh = network::protocol::world_host;
    } // namespace

    fake_host_channel::fake_host_channel(const std::uint8_t index, const bool debug_mode) :
        index_{ index },
        debug_mode_{ debug_mode }
    {}

    fake_host_channel::~fake_host_channel()
    {
        std::vector<std::jthread> threads;
        {
            const std::scoped_lock lock{ mutex_ };
            threads = std::move(threads_);
        }
        threads.clear(); // joins
    }

    void fake_host_channel::script(const wh::host_phase phase, const std::uint64_t step, fake_phase_script script)
    {
        const std::scoped_lock lock{ mutex_ };
        scripts_[{ phase, step }] = std::move(script);
    }

    void fake_host_channel::set_drive(drive_model drive)
    {
        drive_ = std::move(drive);
    }

    void fake_host_channel::on_call(call_hook hook)
    {
        on_call_ = std::move(hook);
    }

    world::phase_outcome fake_host_channel::default_outcome(
        const wh::host_phase phase, const std::uint64_t step, const std::int64_t time_ns) const
    {
        if (phase == wh::host_phase::advance)
        {
            wh::advance_reply reply{ .step_index = step };
            if (drive_)
            {
                reply.vehicle_state = drive_(step, time_ns);
            }
            else
            {
                reply.vehicle_state.simulation_time_ns = time_ns;
                reply.vehicle_state.pose.position.x() = index_;
            }
            return { .kind = world::phase_outcome_kind::replied, .reply = std::move(reply) };
        }
        return { .kind = world::phase_outcome_kind::replied,
                 .reply = wh::observe_reply{
                     .step_index = step, .stream_first = 10U * index_, .stream_end = 10U * index_ + 1U } };
    }

    void fake_host_channel::complete_later(
        const std::size_t call,
        const std::chrono::milliseconds delay,
        world::phase_completion done,
        world::phase_outcome outcome)
    {
        const std::scoped_lock lock{ mutex_ };
        threads_.emplace_back(
            [this, call, delay, done = std::move(done), outcome = std::move(outcome)](const std::stop_token&) mutable
            {
                std::this_thread::sleep_for(delay);
                {
                    const std::scoped_lock done_lock{ mutex_ };
                    calls_[call].completed = std::chrono::steady_clock::now();
                }
                done(std::move(outcome));
            });
    }

    void fake_host_channel::advance(wh::advance_request request, world::phase_completion done)
    {
        fake_phase_script script;
        std::size_t call = 0;
        {
            const std::scoped_lock lock{ mutex_ };
            if (const auto found = scripts_.find({ wh::host_phase::advance, request.step_index });
                found != scripts_.end())
            {
                script = found->second;
            }
            call = calls_.size();
            calls_.push_back({ .phase = wh::host_phase::advance, .step = request.step_index });
            pending_.reset();
            if (script.outcome && script.outcome->kind == world::phase_outcome_kind::unresponsive)
            {
                pending_ = { wh::host_phase::advance, request.step_index };
                pending_time_ns_ = request.simulation_time_ns;
            }
        }
        if (on_call_)
        {
            on_call_(wh::host_phase::advance, request.step_index);
        }
        complete_later(
            call,
            script.delay,
            std::move(done),
            script.outcome ? *script.outcome :
                             default_outcome(wh::host_phase::advance, request.step_index, request.simulation_time_ns));
    }

    void fake_host_channel::observe(wh::observe_request request, world::phase_completion done)
    {
        fake_phase_script script;
        std::size_t call = 0;
        {
            const std::scoped_lock lock{ mutex_ };
            if (const auto found = scripts_.find({ wh::host_phase::observe, request.step_index });
                found != scripts_.end())
            {
                script = found->second;
            }
            call = calls_.size();
            calls_.push_back({ .phase = wh::host_phase::observe, .step = request.step_index });
            observes_.push_back(request);
            pending_.reset();
            if (script.outcome && script.outcome->kind == world::phase_outcome_kind::unresponsive)
            {
                pending_ = { wh::host_phase::observe, request.step_index };
                pending_time_ns_ = request.simulation_time_ns;
            }
        }
        if (on_call_)
        {
            on_call_(wh::host_phase::observe, request.step_index);
        }
        complete_later(
            call,
            script.delay,
            std::move(done),
            script.outcome ? *script.outcome :
                             default_outcome(wh::host_phase::observe, request.step_index, request.simulation_time_ns));
    }

    void fake_host_channel::retry_pending(world::phase_completion done)
    {
        fake_phase_script script;
        std::size_t call = 0;
        std::pair<wh::host_phase, std::uint64_t> pending;
        std::int64_t time_ns = 0;
        {
            std::unique_lock lock{ mutex_ };
            if (!pending_)
            {
                lock.unlock();
                done({ .kind = world::phase_outcome_kind::failed, .message = "there's no pending phase to retry" });
                return;
            }
            pending = *pending_;
            time_ns = pending_time_ns_;
            script = scripts_[pending];
            call = calls_.size();
            calls_.push_back({ .phase = pending.first, .step = pending.second, .retry = true });
            pending_.reset();
        }
        if (on_call_)
        {
            on_call_(pending.first, pending.second);
        }
        complete_later(
            call,
            script.retry_delay,
            std::move(done),
            script.retry_outcome ? *script.retry_outcome : default_outcome(pending.first, pending.second, time_ns));
    }

    world::host_channel_status fake_host_channel::status() const
    {
        return { .silence = std::chrono::milliseconds{ 0 }, .debug_mode = debug_mode_ };
    }

    std::vector<fake_channel_call> fake_host_channel::calls() const
    {
        const std::scoped_lock lock{ mutex_ };
        return calls_;
    }

    std::vector<wh::observe_request> fake_host_channel::observe_requests() const
    {
        const std::scoped_lock lock{ mutex_ };
        return observes_;
    }
} // namespace avis::tests
