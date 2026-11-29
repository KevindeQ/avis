#include "driver_host/scene_stream.h"

#include "avis/log.h"

#include <array>
#include <cstddef>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        using channel = network::keys::host_scene_channel;

        constexpr std::array channels{
            channel::entity, channel::transform, channel::properties, channel::geometry, channel::event
        };
    } // namespace

    result<scene_stream> scene_stream::create(network::session& session, const run_binding& binding)
    {
        scene_stream stream;
        for (const channel wanted : channels)
        {
            const auto key = network::keys::host_scene(binding.session_id, binding.host_id, wanted);
            if (!key)
            {
                return std::unexpected{ key.error() };
            }
            auto publisher = session.declare_publisher(
                *key,
                { .reliability = network::reliability::reliable, .congestion = network::congestion_control::block });
            if (!publisher)
            {
                return std::unexpected{ std::move(publisher).error() };
            }
            stream.publishers_.push_back(std::move(*publisher));
        }
        return stream;
    }

    void scene_stream::publish(const std::span<const stream_frame> frames)
    {
        for (const stream_frame& message : frames)
        {
            const auto index = static_cast<std::size_t>(message.channel);
            if (index >= publishers_.size())
            {
                log::get("driver_host")->error("no publisher for scene channel {}", index);
                continue;
            }
            if (const auto put = publishers_[index].put(message.frame.clone()); !put)
            {
                log::get("driver_host")
                    ->error(
                        "a scene stream message on {} wasn't published: {}",
                        publishers_[index].key(),
                        put.error().message);
            }
        }
    }
} // namespace avis::driver_host
