#include "simulation/remote_logs.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace avis::workbench::simulation
{
    remote_logs::remote_logs(std::function<void()> wake, const std::size_t capacity) :
        wake_{ std::move(wake) },
        capacity_{ std::max<std::size_t>(capacity, 1) }
    {}

    remote_logs::~remote_logs()
    {
        subscribers_.clear(); // a handler may be running: it finishes before the subscriber goes
    }

    result<std::unique_ptr<remote_logs>> remote_logs::subscribe(
        network::session& session,
        const std::string_view session_id,
        const std::string_view world_id,
        const std::vector<std::string>& host_ids,
        std::function<void()> wake)
    {
        auto logs = std::make_unique<remote_logs>(std::move(wake));
        const auto add = [&](result<std::string> key, std::string source, const bool telemetry = false) -> result<void>
        {
            if (!key)
            {
                return std::unexpected{ std::move(key).error() };
            }
            remote_logs* const self = logs.get();
            auto subscriber = session.declare_subscriber(
                *key,
                [self, source = std::move(source), telemetry](const network::message_view sample)
                {
                    if (telemetry)
                    {
                        self->receive_telemetry(source, sample.payload());
                    }
                    else
                    {
                        self->receive(source, sample.payload());
                    }
                });
            if (!subscriber)
            {
                return std::unexpected{ std::move(subscriber).error() };
            }
            logs->subscribers_.push_back(std::move(*subscriber));
            return {};
        };

        if (auto added = add(network::keys::world_log(session_id, world_id), "world"); !added)
        {
            return std::unexpected{ std::move(added).error() };
        }
        if (auto added = add(network::keys::world_telemetry(session_id, world_id), "world", true); !added)
        {
            return std::unexpected{ std::move(added).error() };
        }
        for (const std::string& host : host_ids)
        {
            if (auto added = add(network::keys::host_log(session_id, host), host); !added)
            {
                return std::unexpected{ std::move(added).error() };
            }
            if (auto added = add(network::keys::host_telemetry(session_id, host), host, true); !added)
            {
                return std::unexpected{ std::move(added).error() };
            }
        }
        return logs;
    }

    void remote_logs::receive(const std::string_view source, const std::span<const std::byte> frame)
    {
        auto decoded = network::decode_message<network::protocol::log_record>(frame);
        bool first = false;
        {
            const std::scoped_lock lock{ mutex_ };
            if (!decoded)
            {
                ++dropped_;
                return;
            }
            first = pending_.empty();
            pending_.push_back({ .source = std::string{ source }, .record = std::move(decoded->second) });
            while (pending_.size() > capacity_)
            {
                pending_.pop_front();
                ++dropped_;
            }
        }
        if (first && wake_)
        {
            wake_();
        }
    }

    std::vector<remote_log> remote_logs::take()
    {
        std::deque<remote_log> taken;
        {
            const std::scoped_lock lock{ mutex_ };
            taken.swap(pending_);
        }
        return { std::make_move_iterator(taken.begin()), std::make_move_iterator(taken.end()) };
    }

    void remote_logs::receive_telemetry(const std::string_view source, const std::span<const std::byte> frame)
    {
        auto decoded = network::decode_message<network::protocol::telemetry>(frame);
        const std::scoped_lock lock{ mutex_ };
        if (!decoded)
        {
            ++dropped_;
            return;
        }
        const auto found = std::ranges::find(telemetry_, source, &remote_telemetry::source);
        if (found != telemetry_.end())
        {
            found->telemetry = std::move(decoded->second);
        }
        else
        {
            telemetry_.push_back({ .source = std::string{ source }, .telemetry = std::move(decoded->second) });
        }
    }

    std::vector<remote_telemetry> remote_logs::take_telemetry()
    {
        std::vector<remote_telemetry> taken;
        const std::scoped_lock lock{ mutex_ };
        taken.swap(telemetry_);
        return taken;
    }

    std::size_t remote_logs::dropped() const
    {
        const std::scoped_lock lock{ mutex_ };
        return dropped_;
    }
} // namespace avis::workbench::simulation
