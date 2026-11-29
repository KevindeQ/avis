#include "world/sensors/sample_publisher.h"

#include "avis/log.h"
#include "avis/network/message_buffer.h"

#include <algorithm>
#include <utility>

namespace avis::world::sensors
{
    namespace wh = network::protocol::world_host;

    result<std::unique_ptr<sample_publisher>> sample_publisher::create(network::session& session, const wired_run& run)
    {
        std::unique_ptr<sample_publisher> samples{ new sample_publisher{ session } };
        for (const wired_host& host : run.hosts)
        {
            for (const run_sensor& sensor : host.sensors)
            {
                auto publisher = session.declare_publisher(
                    sensor.key,
                    { .reliability = network::reliability::reliable,
                      .congestion = network::congestion_control::block,
                      .shared_memory = true });
                if (!publisher)
                {
                    return std::unexpected{ std::move(publisher).error() };
                }
                samples->publishers_.emplace(sensor.key, std::move(*publisher));
            }
        }
        return samples;
    }

    void sample_publisher::publish(const std::string_view key, const std::span<const std::byte> frame)
    {
        const auto found = publishers_.find(key);
        if (found == publishers_.end())
        {
            log::get("world")->error("a sample on {} wasn't published: no sensor of the run has the key", key);
            return;
        }
        if (auto sent = put(found->second, frame); !sent)
        {
            log::get("world")->error("a sample on {} wasn't published: {}", key, sent.error().message);
        }
    }

    result<void> sample_publisher::put(network::publisher& publisher, const std::span<const std::byte> frame)
    {
        auto buffer = session_.allocate(publisher, frame.size());
        if (!buffer)
        {
            return std::unexpected{ std::move(buffer).error() };
        }
        std::ranges::copy(frame, buffer->data());
        return publisher.put(std::move(*buffer));
    }

    wh::image_encoding image_encoding_for(const bool local_host, const wh::pixel_format format) noexcept
    {
        const bool has_qoi = format == wh::pixel_format::rgb8 || format == wh::pixel_format::rgba8;
        return !local_host && has_qoi ? wh::image_encoding::qoi : wh::image_encoding::raw;
    }
} // namespace avis::world::sensors
