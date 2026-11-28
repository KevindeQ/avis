#include "world/host_coordinator.h"

#include <algorithm>
#include <format>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace control = network::protocol::world;
        namespace wh = network::protocol::world_host;

        std::string_view phase_name(const wh::host_phase phase) noexcept
        {
            return phase == wh::host_phase::advance ? "advance" : "observe";
        }

        template<typename Reply>
        host_phase_result judge_reply(const Reply& reply, const wh::host_phase phase, const std::uint64_t step)
        {
            switch (reply.status)
            {
            case wh::phase_status::ok:
                break;
            case wh::phase_status::host_fault:
                return { .status = control::step_status::host_fault, .message = reply.fault_message };
            case wh::phase_status::out_of_order:
                return { .status = control::step_status::host_fault,
                         .message = std::format(
                             "the host answered {} {} with out_of_order{}{}",
                             phase_name(phase),
                             step,
                             reply.fault_message.empty() ? "" : ": ",
                             reply.fault_message) };
            }
            if (reply.step_index != step)
            {
                return { .status = control::step_status::host_fault,
                         .message = std::format(
                             "the host answered {} {} for step {}", phase_name(phase), step, reply.step_index) };
            }
            return {};
        }
    } // namespace

    std::string_view to_string(const phase_outcome_kind kind) noexcept
    {
        switch (kind)
        {
        case phase_outcome_kind::replied:
            return "replied";
        case phase_outcome_kind::unresponsive:
            return "unresponsive";
        case phase_outcome_kind::lost:
            return "lost";
        case phase_outcome_kind::failed:
            return "failed";
        }
        return "unknown";
    }

    host_phase_result judge(const phase_outcome& outcome, const wh::host_phase phase, const std::uint64_t step)
    {
        host_phase_result result;
        switch (outcome.kind)
        {
        case phase_outcome_kind::replied:
            if (phase == wh::host_phase::advance)
            {
                if (const auto* reply = std::get_if<wh::advance_reply>(&outcome.reply))
                {
                    result = judge_reply(*reply, phase, step);
                }
                else
                {
                    result = { .status = control::step_status::host_fault,
                               .message = "the host's advance reply is missing" };
                }
            }
            else if (const auto* reply = std::get_if<wh::observe_reply>(&outcome.reply))
            {
                result = judge_reply(*reply, phase, step);
            }
            else
            {
                result = { .status = control::step_status::host_fault,
                           .message = "the host's observe reply is missing" };
            }
            break;
        case phase_outcome_kind::unresponsive:
            result = { .status = control::step_status::host_unresponsive,
                       .message = outcome.message.empty() ? std::format("no answer to {} {}", phase_name(phase), step) :
                                                            outcome.message };
            break;
        case phase_outcome_kind::lost:
            result = { .status = control::step_status::host_lost,
                       .message = outcome.message.empty() ? std::string{ "the host's session token disappeared" } :
                                                            outcome.message };
            break;
        case phase_outcome_kind::failed:
            result = { .status = control::step_status::host_fault,
                       .message = std::format("{} {} failed: {}", phase_name(phase), step, outcome.message) };
            break;
        }
        result.outcome = outcome;
        return result;
    }

    std::vector<wh::advance_reply> phase_result::advance_replies() const
    {
        std::vector<wh::advance_reply> replies;
        if (status != control::step_status::ok)
        {
            return replies;
        }
        for (const host_phase_result& host : hosts)
        {
            replies.push_back(std::get<wh::advance_reply>(host.outcome.reply));
        }
        return replies;
    }

    std::vector<wh::observe_reply> phase_result::observe_replies() const
    {
        std::vector<wh::observe_reply> replies;
        if (status != control::step_status::ok)
        {
            return replies;
        }
        for (const host_phase_result& host : hosts)
        {
            replies.push_back(std::get<wh::observe_reply>(host.outcome.reply));
        }
        return replies;
    }

    host_coordinator::host_coordinator(std::vector<coordinated_host> hosts) : hosts_{ std::move(hosts) }
    {
        outcomes_.resize(hosts_.size());
        in_flight_.resize(hosts_.size(), false);
    }

    void host_coordinator::advance(const wh::advance_request& request, phase_result_completion done)
    {
        std::vector<std::size_t> all(hosts_.size());
        {
            const std::scoped_lock lock{ mutex_ };
            phase_ = wh::host_phase::advance;
            step_ = request.step_index;
            advance_request_ = request;
            observe_requests_.clear();
            std::ranges::fill(outcomes_, std::nullopt);
            done_ = std::move(done);
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                all[i] = i;
            }
        }
        start(std::move(all), false);
    }

    void host_coordinator::observe(std::vector<wh::observe_request> requests, phase_result_completion done)
    {
        std::vector<std::size_t> all(hosts_.size());
        {
            const std::scoped_lock lock{ mutex_ };
            phase_ = wh::host_phase::observe;
            step_ = requests.empty() ? 0 : requests.front().step_index;
            requests.resize(hosts_.size(), wh::observe_request{ .step_index = step_ });
            observe_requests_ = std::move(requests);
            std::ranges::fill(outcomes_, std::nullopt);
            done_ = std::move(done);
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                all[i] = i;
            }
        }
        start(std::move(all), false);
    }

    void host_coordinator::resume(phase_result_completion done)
    {
        std::vector<std::size_t> silent;
        {
            const std::scoped_lock lock{ mutex_ };
            if (!resumable_ || running_)
            {
                phase_result refused{ .phase = phase_,
                                      .step = step_,
                                      .status = control::step_status::world_fault,
                                      .message = "there's no phase to resume" };
                done(std::move(refused));
                return;
            }
            for (std::size_t i = 0; i < hosts_.size(); ++i)
            {
                if (outcomes_[i] && outcomes_[i]->kind == phase_outcome_kind::unresponsive)
                {
                    outcomes_[i].reset();
                    silent.push_back(i);
                }
            }
            done_ = std::move(done);
        }
        start(std::move(silent), true);
    }

    void host_coordinator::start(std::vector<std::size_t> hosts, const bool retry)
    {
        std::uint64_t generation = 0;
        wh::host_phase phase = wh::host_phase::advance;
        std::vector<wh::observe_request> observe_requests;
        wh::advance_request advance_request;
        {
            const std::scoped_lock lock{ mutex_ };
            generation = ++generation_;
            running_ = true;
            resumable_ = false;
            remaining_ = hosts.size();
            for (const std::size_t i : hosts)
            {
                in_flight_[i] = true;
            }
            phase = phase_;
            advance_request = advance_request_;
            if (phase == wh::host_phase::observe && !retry)
            {
                observe_requests = observe_requests_;
            }
        }
        if (hosts.empty())
        {
            finish_host(generation, hosts_.size(), {});
            return;
        }
        // The hosts' phases run concurrently: each call only starts its host's
        for (const std::size_t i : hosts)
        {
            phase_completion done = [this, generation, i](phase_outcome outcome)
            { finish_host(generation, i, std::move(outcome)); };
            host_channel& channel = *hosts_[i].channel;
            if (retry)
            {
                channel.retry_pending(std::move(done));
            }
            else if (phase == wh::host_phase::advance)
            {
                channel.advance(advance_request, std::move(done));
            }
            else
            {
                channel.observe(std::move(observe_requests[i]), std::move(done));
            }
        }
    }

    void host_coordinator::finish_host(const std::uint64_t generation, const std::size_t index, phase_outcome outcome)
    {
        phase_result result;
        phase_result_completion done;
        {
            const std::scoped_lock lock{ mutex_ };
            if (generation != generation_ || !running_)
            {
                return;
            }
            if (index < hosts_.size())
            {
                outcomes_[index] = std::move(outcome);
                in_flight_[index] = false;
                --remaining_;
            }
            if (remaining_ > 0)
            {
                return;
            }

            // Every host is in: combined in host-index order, whatever order they arrived in
            running_ = false;
            result.phase = phase_;
            result.step = step_;
            for (std::size_t i = 0; i < hosts_.size(); ++i)
            {
                host_phase_result host = judge(*outcomes_[i], phase_, step_);
                if (host.status != control::step_status::ok && result.status == control::step_status::ok)
                {
                    result.status = host.status;
                    result.host_id = hosts_[i].host_id;
                    result.message = host.message;
                }
                if (host.status == control::step_status::host_unresponsive)
                {
                    resumable_ = true;
                }
                result.hosts.push_back(std::move(host));
            }
            done = std::move(done_);
        }
        done(std::move(result));
    }

    std::optional<std::pair<wh::host_phase, std::uint64_t>> host_coordinator::pending() const
    {
        const std::scoped_lock lock{ mutex_ };
        if (!resumable_)
        {
            return std::nullopt;
        }
        return std::pair{ phase_, step_ };
    }

    std::vector<protocol::waiting_host> host_coordinator::waiting_for() const
    {
        std::vector<std::size_t> waiting;
        protocol::host_wait_phase phase = protocol::host_wait_phase::advance;
        {
            const std::scoped_lock lock{ mutex_ };
            phase = phase_ == wh::host_phase::advance ? protocol::host_wait_phase::advance :
                                                        protocol::host_wait_phase::observe;
            for (std::size_t i = 0; i < hosts_.size(); ++i)
            {
                const bool silent = outcomes_[i] && outcomes_[i]->kind == phase_outcome_kind::unresponsive;
                if ((running_ && in_flight_[i]) || (resumable_ && silent))
                {
                    waiting.push_back(i);
                }
            }
        }
        std::vector<protocol::waiting_host> hosts;
        for (const std::size_t i : waiting)
        {
            const host_channel_status status = hosts_[i].channel->status();
            hosts.push_back(
                { .host_id = hosts_[i].host_id,
                  .phase = phase,
                  .last_heartbeat_age_ms = status.silence ? static_cast<std::uint32_t>(std::min<std::int64_t>(
                                                                status.silence->count(), UINT32_MAX)) :
                                                            0,
                  .debug_mode = static_cast<std::uint8_t>(status.debug_mode ? 1 : 0) });
        }
        return hosts;
    }
} // namespace avis::world
