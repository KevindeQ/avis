#include "world/zenoh_scene_sink.h"

#include "avis/log.h"
#include "avis/network/message_buffer.h"

#include <utility>

namespace avis::world
{
    result<std::unique_ptr<zenoh_scene_sink>> zenoh_scene_sink::create(network::session& session, const wired_run& run)
    {
        std::unique_ptr<zenoh_scene_sink> sink{ new zenoh_scene_sink };
        for (std::size_t i = 0; i < channel_count; ++i)
        {
            const auto channel = static_cast<network::keys::world_scene_channel>(i);
            auto key = network::keys::world_scene(run.session_id, run.world_id, channel);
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
        for (const wired_host& host : run.hosts)
        {
            const std::string& host_id = host.host->request.host_id;
            auto key = network::keys::objects(run.session_id, run.world_id, host_id);
            if (!key)
            {
                return std::unexpected{ std::move(key).error() };
            }
            auto publisher = session.declare_publisher(*key, { .reliability = network::reliability::reliable });
            if (!publisher)
            {
                return std::unexpected{ std::move(publisher).error() };
            }
            sink->objects_.emplace(host_id, std::move(*publisher));
        }
        return sink;
    }

    void zenoh_scene_sink::publish_objects(const std::string_view host_id, const std::span<const std::byte> frame)
    {
        const auto found = objects_.find(host_id);
        if (found == objects_.end())
        {
            log::get("world")->error("no publisher for the objects of {}", host_id);
            return;
        }
        if (auto put = found->second.put(network::message_buffer::copy_of(frame)); !put)
        {
            log::get("world")->error(
                "an ideal_objects record of {} wasn't published: {}", host_id, put.error().message);
        }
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
} // namespace avis::world
