#include "world/zenoh_scene_sink.h"

#include "avis/log.h"
#include "avis/network/message_buffer.h"

#include <utility>

namespace avis::world
{
    result<std::unique_ptr<zenoh_scene_sink>> zenoh_scene_sink::create(
        network::session& session, const std::string_view session_id, const std::string_view world_id)
    {
        std::unique_ptr<zenoh_scene_sink> sink{ new zenoh_scene_sink };
        for (std::size_t i = 0; i < channel_count; ++i)
        {
            const auto channel = static_cast<network::keys::world_scene_channel>(i);
            auto key = network::keys::world_scene(session_id, world_id, channel);
            if (!key)
            {
                return std::unexpected{ std::move(key).error() };
            }
            auto publisher = session.declare_publisher(*key, { .reliability = network::reliability::reliable });
            if (!publisher)
            {
                return std::unexpected{ std::move(publisher).error() };
            }
            sink->keys_[i] = std::move(*key);
            sink->publishers_[i].emplace(std::move(*publisher));
        }
        return sink;
    }

    void zenoh_scene_sink::publish(
        const network::keys::world_scene_channel channel, const std::span<const std::byte> frame)
    {
        const auto index = static_cast<std::size_t>(channel);
        if (index >= channel_count || !publishers_[index])
        {
            log::get("world")->error("no publisher for scene channel {}", index);
            return;
        }
        if (auto put = publishers_[index]->put(network::message_buffer::copy_of(frame)); !put)
        {
            log::get("world")->error(
                "a scene stream message on {} wasn't published: {}", keys_[index], put.error().message);
        }
    }

    void zenoh_sample_sink::publish(const std::string_view key, const std::span<const std::byte> frame)
    {
        auto found = publishers_.find(key);
        if (found == publishers_.end())
        {
            auto publisher = session_.declare_publisher(key, { .reliability = network::reliability::reliable });
            if (!publisher)
            {
                log::get("world")->error("no publisher for {}: {}", key, publisher.error().message);
                return;
            }
            found = publishers_.emplace(std::string{ key }, std::move(*publisher)).first;
        }
        if (auto put = found->second.put(network::message_buffer::copy_of(frame)); !put)
        {
            log::get("world")->error("a sample on {} wasn't published: {}", key, put.error().message);
        }
    }
} // namespace avis::world
