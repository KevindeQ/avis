#include "driver_host/sample_receiver.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <type_traits>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace wh = network::protocol::world_host;

        std::unexpected<error> invalid(std::string message)
        {
            return std::unexpected{ network::make_error(
                network::protocol_error_kind::invalid_value, std::move(message)) };
        }

        std::unexpected<error> missing_sample(std::string message)
        {
            return std::unexpected{ network::make_error(network::network_error_kind::no_reply, std::move(message)) };
        }
    } // namespace

    result<std::unique_ptr<sample_receiver>> sample_receiver::start(
        network::session& session,
        const std::string_view world_id,
        const std::span<const wh::subscribed_sensor> sensors)
    {
        std::unique_ptr<sample_receiver> receiver{ new sample_receiver };
        receiver->sensors_ = std::vector<staged_sensor>(sensors.size()); // not copyable, so nothing may grow it
        for (std::size_t i = 0; i < sensors.size(); ++i)
        {
            receiver->sensors_[i].name = sensors[i].name;
            receiver->sensors_[i].id = sensors[i].sensor_id;
        }
        const auto key = network::keys::world_liveliness(world_id);
        if (!key)
        {
            return std::unexpected{ key.error() };
        }
        sample_receiver* const self = receiver.get();
        auto watch = session.watch_liveliness(
            *key,
            [self](std::string_view, const network::liveliness_event event)
            {
                if (event == network::liveliness_event::disappeared)
                {
                    const std::scoped_lock lock{ self->mutex_ };
                    self->world_gone_ = true;
                    self->changed_.notify_all();
                }
            });
        if (!watch)
        {
            return std::unexpected{ std::move(watch).error() };
        }
        receiver->watch_.emplace(std::move(*watch));
        for (std::size_t i = 0; i < sensors.size(); ++i)
        {
            auto subscriber = session.declare_subscriber(
                sensors[i].key, [self, i](const network::message_view sample) { self->stage(i, sample); });
            if (!subscriber)
            {
                return std::unexpected{ std::move(subscriber).error() };
            }
            receiver->subscribers_.push_back(std::move(*subscriber));
        }
        return receiver;
    }

    void sample_receiver::stage(const std::size_t sensor, const network::message_view& sample)
    {
        const auto header = network::decode_header(sample.payload());
        staged_sensor& target = sensors_[sensor];
        {
            const std::scoped_lock lock{ mutex_ };
            if (!header)
            {
                if (!damage_)
                {
                    damage_ = std::format("a sample of sensor '{}': {}", target.name, header.error().message);
                    changed_.notify_all();
                }
                return;
            }
            if (header->sequence < target.next || target.frames.contains(header->sequence))
            {
                return; // a retry's duplicate
            }
        }
        auto frame = network::message_buffer::copy_of(sample); // up to 32 MiB, without the lock
        const std::scoped_lock lock{ mutex_ };
        if (header->sequence >= target.next)
        {
            target.frames.try_emplace(header->sequence, std::move(frame));
            changed_.notify_all();
        }
    }

    result<std::vector<received_sample>> sample_receiver::wait_for(
        const std::span<const wh::sensor_range> ranges,
        const stdexec::inplace_stop_token& stop,
        const std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        const auto wake = [this]() noexcept
        {
            const std::scoped_lock lock{ mutex_ };
            changed_.notify_all();
        };
        const stdexec::inplace_stop_callback<std::remove_const_t<decltype(wake)>> on_stop{
            stop, wake
        }; // before the lock: it may call wake at once

        std::unique_lock lock{ mutex_ };
        std::vector<const wh::sensor_range*> wanted(sensors_.size(), nullptr);
        for (const wh::sensor_range& range : ranges)
        {
            const auto found = std::ranges::find(sensors_, range.sensor_id, &staged_sensor::id);
            if (found == sensors_.end())
            {
                return invalid(std::format("a sample range of sensor {}, which isn't one", range.sensor_id));
            }
            const auto index = static_cast<std::size_t>(found - sensors_.begin());
            if (wanted[index] != nullptr)
            {
                return invalid(std::format("two sample ranges of sensor '{}'", found->name));
            }
            if (range.end < range.first || range.first < found->next)
            {
                return invalid(
                    std::format(
                        "the sample range [{}, {}) of sensor '{}', whose next sequence is {}",
                        range.first,
                        range.end,
                        found->name,
                        found->next));
            }
            wanted[index] = &range;
        }

        // The staged sequences are unique, so counting those in a range is enough
        const auto incomplete = [&]() -> const staged_sensor*
        {
            for (std::size_t i = 0; i < sensors_.size(); ++i)
            {
                if (wanted[i] == nullptr)
                {
                    continue;
                }
                const auto& frames = sensors_[i].frames;
                const auto arrived = static_cast<std::uint64_t>(
                    std::distance(frames.lower_bound(wanted[i]->first), frames.lower_bound(wanted[i]->end)));
                if (arrived != wanted[i]->end - wanted[i]->first)
                {
                    return &sensors_[i];
                }
            }
            return nullptr;
        };
        for (const staged_sensor* sensor = incomplete(); sensor != nullptr; sensor = incomplete())
        {
            if (stop.stop_requested())
            {
                return std::unexpected{ make_error(generic_error_kind::cancelled, "the host is stopping") };
            }
            if (damage_)
            {
                return invalid(*damage_);
            }
            if (world_gone_)
            {
                return missing_sample(
                    std::format("the World is gone, and a sample of sensor '{}' hasn't arrived", sensor->name));
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                return missing_sample(std::format("a sample of sensor '{}' hasn't arrived", sensor->name));
            }
            changed_.wait_until(lock, deadline);
        }

        std::vector<received_sample> samples;
        for (std::size_t i = 0; i < sensors_.size(); ++i)
        {
            if (wanted[i] == nullptr)
            {
                continue;
            }
            staged_sensor& sensor = sensors_[i];
            const auto first = sensor.frames.lower_bound(wanted[i]->first);
            const auto end = sensor.frames.lower_bound(wanted[i]->end);
            for (auto frame = first; frame != end; ++frame)
            {
                samples.push_back({ .sensor = i, .sequence = frame->first, .frame = std::move(frame->second) });
            }
            sensor.frames.erase(sensor.frames.begin(), end);
            sensor.next = wanted[i]->end;
        }
        return samples;
    }
} // namespace avis::driver_host
