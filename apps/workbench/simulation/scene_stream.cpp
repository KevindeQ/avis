#include "simulation/scene_stream.h"

#include "avis/detail/check.h"
#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/simulation/run_file_hash.h"

#include <algorithm>
#include <array>
#include <format>
#include <type_traits>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace keys = network::keys;

        constexpr const char* logger_name = "workbench";

        constexpr std::array world_channels{
            std::pair{ stream_channel::entity, keys::world_scene_channel::entity },
            std::pair{ stream_channel::tiles, keys::world_scene_channel::tiles },
            std::pair{ stream_channel::transform, keys::world_scene_channel::transform },
            std::pair{ stream_channel::vehicle, keys::world_scene_channel::vehicle },
            std::pair{ stream_channel::properties, keys::world_scene_channel::properties },
            std::pair{ stream_channel::geometry, keys::world_scene_channel::geometry },
            std::pair{ stream_channel::event, keys::world_scene_channel::event },
        };

        constexpr std::array host_channels{
            std::pair{ stream_channel::entity, keys::host_scene_channel::entity },
            std::pair{ stream_channel::transform, keys::host_scene_channel::transform },
            std::pair{ stream_channel::properties, keys::host_scene_channel::properties },
            std::pair{ stream_channel::geometry, keys::host_scene_channel::geometry },
            std::pair{ stream_channel::event, keys::host_scene_channel::event },
        };

        std::unexpected<error> invalid(std::string message)
        {
            return std::unexpected{ network::make_error(
                network::protocol_error_kind::invalid_value, std::move(message)) };
        }

        template<typename Message>
        result<scene_message> decode_as(const std::span<const std::byte> frame)
        {
            auto decoded = network::decode_message<Message>(frame);
            if (!decoded)
            {
                return std::unexpected{ std::move(decoded).error() };
            }
            if constexpr (requires { protocol::validate(decoded->second); })
            {
                if (auto valid = protocol::validate(decoded->second); !valid)
                {
                    return std::unexpected{ std::move(valid).error() };
                }
            }
            return scene_message{ std::move(decoded->second) };
        }

        template<std::size_t Index = 0>
        result<scene_message> decode(const stream_channel channel, const std::span<const std::byte> frame)
        {
            if constexpr (Index + 1 < std::variant_size_v<scene_message>)
            {
                if (static_cast<std::size_t>(channel) != Index)
                {
                    return decode<Index + 1>(channel, frame);
                }
            }
            return decode_as<std::variant_alternative_t<Index, scene_message>>(frame);
        }

        // None for an ideal_objects record: its request's step is the host's
        std::optional<std::uint64_t> step_of(const scene_message& message)
        {
            return std::visit(
                []<typename Message>(const Message& value) -> std::optional<std::uint64_t>
                {
                    if constexpr (requires { value.step_index; })
                    {
                        return value.step_index;
                    }
                    else
                    {
                        return std::nullopt;
                    }
                },
                message);
        }
    } // namespace

    scene_stream::scene_stream(std::vector<std::string> host_ids, scene_stream_options options) :
        options_{ std::move(options) }
    {
        sources_.resize(host_ids.size() + 1);
        for (std::size_t host = 0; host < host_ids.size(); ++host)
        {
            sources_[host + 1].id = std::move(host_ids[host]);
        }
    }

    result<std::unique_ptr<scene_stream>> scene_stream::subscribe(
        network::session& session,
        const std::string_view session_id,
        const std::string_view world_id,
        const std::span<const std::string> host_ids,
        scene_stream_options options)
    {
        auto stream = std::make_unique<scene_stream>(
            std::vector<std::string>{ host_ids.begin(), host_ids.end() }, std::move(options));
        scene_stream* const self = stream.get();
        const auto declare = [&](const result<std::string>& key,
                                 const std::size_t source,
                                 const stream_channel channel,
                                 const std::size_t objects_of = 0) -> result<void>
        {
            if (!key)
            {
                return std::unexpected{ key.error() };
            }
            auto subscriber = session.declare_subscriber(
                *key,
                [self, source, channel, objects_of](const network::message_view sample)
                { self->receive(source, channel, sample.payload(), objects_of); });
            if (!subscriber)
            {
                return std::unexpected{ std::move(subscriber).error() };
            }
            self->subscribers_.push_back(std::move(*subscriber));
            return {};
        };

        for (const auto& [channel, key] : world_channels)
        {
            if (auto declared = declare(keys::world_scene(session_id, world_id, key), 0, channel); !declared)
            {
                return std::unexpected{ std::move(declared).error() };
            }
        }
        for (std::size_t host = 0; host < host_ids.size(); ++host)
        {
            if (auto declared =
                    declare(keys::objects(session_id, world_id, host_ids[host]), 0, stream_channel::objects, host);
                !declared)
            {
                return std::unexpected{ std::move(declared).error() };
            }
            for (const auto& [channel, key] : host_channels)
            {
                if (auto declared = declare(keys::host_scene(session_id, host_ids[host], key), host + 1, channel);
                    !declared)
                {
                    return std::unexpected{ std::move(declared).error() };
                }
            }
        }
        return stream;
    }

    void scene_stream::receive(
        const std::size_t source,
        const stream_channel channel,
        const std::span<const std::byte> frame,
        const std::size_t objects_of)
    {
        const bool known =
            source < sources_.size() && (channel != stream_channel::objects || objects_of < host_count());
        if (!AVIS_CHECK(logger_name, known, "scene_stream: a message of a source that isn't one"))
        {
            return;
        }
        std::uint64_t run = 0;
        {
            const std::scoped_lock lock{ mutex_ };
            run = sources_[source].run;
        }
        // A damaged header's frame is kept too: drain() reports it
        const auto header = network::decode_header(frame);
        arrived_frame received{ .source = source,
                                .channel = channel,
                                .objects_of = objects_of,
                                .sequence = header ? header->sequence : 0,
                                .frame = network::message_buffer::copy_of(frame) };
        {
            const std::scoped_lock lock{ mutex_ };
            if (run == sources_[source].run)
            {
                arrived_.push_back(std::move(received));
            }
        }
        last_arrival_.store(clock::now().time_since_epoch().count(), std::memory_order_release);
        if (options_.arrived)
        {
            options_.arrived();
        }
    }

    void scene_stream::begin_run()
    {
        {
            const std::scoped_lock lock{ mutex_ };
            arrived_.clear();
            for (source_state& source : sources_)
            {
                ++source.run;
            }
        }
        for (source_state& source : sources_)
        {
            source.next = 0;
            source.staged.clear();
        }
        damage_.clear();
    }

    void scene_stream::restart_host(const std::size_t host)
    {
        if (!AVIS_CHECK(logger_name, host < host_count(), "scene_stream: a host that isn't one"))
        {
            return;
        }
        {
            const std::scoped_lock lock{ mutex_ };
            ++sources_[host + 1].run;
            std::erase_if(arrived_, [&](const arrived_frame& received) { return received.source == host + 1; });
        }
        sources_[host + 1].next = 0;
        sources_[host + 1].staged.clear();
        std::erase_if(damage_, [&](const damage& found) { return found.source == host + 1; });
    }

    void scene_stream::drain()
    {
        std::vector<arrived_frame> arrived;
        {
            const std::scoped_lock lock{ mutex_ };
            arrived.swap(arrived_);
        }
        for (const arrived_frame& received : arrived)
        {
            source_state& source = sources_[received.source];
            const auto header = network::decode_header(received.frame.span());
            if (header && received.sequence < source.next)
            {
                continue; // a retry's duplicate
            }
            auto message = decode(received.channel, received.frame.span());
            if (!message)
            {
                damage_.push_back(
                    { .source = received.source,
                      .sequence = header ? std::optional{ header->sequence } : std::nullopt,
                      .message = std::format(
                          "a message of {} can't be read: {}",
                          source_name(received.source),
                          message.error().message) });
                log::get(logger_name)->warn("scene stream: {}", damage_.back().message);
                continue;
            }
            std::erase_if(
                damage_,
                [&](const damage& found)
                { return found.source == received.source && found.sequence == received.sequence; });
            source.staged.insert_or_assign(
                received.sequence,
                staged_message{ .objects_of = received.objects_of,
                                .message = std::move(*message),
                                .frame_hash = avis::simulation::content_hash(received.frame.span()),
                                .frame_size = received.frame.span().size() });
        }
    }

    result<std::vector<std::size_t>> scene_stream::validate(const protocol::world::step_result& result) const
    {
        if (result.sources.empty() || !result.sources.front().source.empty())
        {
            return invalid(std::format("step {}: the World isn't the first source", result.step_index));
        }
        std::vector<std::size_t> order;
        for (const protocol::world::source_range& range : result.sources)
        {
            const auto found = std::ranges::find(sources_, range.source, &source_state::id);
            if (found == sources_.end())
            {
                return invalid(std::format("step {}: '{}' isn't a source", result.step_index, range.source));
            }
            const auto position = static_cast<std::size_t>(found - sources_.begin());
            if (std::ranges::contains(order, position))
            {
                return invalid(std::format("step {}: {} is listed twice", result.step_index, source_name(position)));
            }
            if (range.stream_end < range.stream_first || range.stream_first != found->next)
            {
                return invalid(
                    std::format(
                        "step {}: the range [{}, {}) of {}, whose next sequence is {}",
                        result.step_index,
                        range.stream_first,
                        range.stream_end,
                        source_name(position),
                        found->next));
            }
            order.push_back(position);
        }
        return order;
    }

    std::optional<scene_stream::missing_message> scene_stream::first_missing(
        const protocol::world::step_result& result, const std::span<const std::size_t> order)
    {
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            source_state& source = sources_[order[i]];
            for (std::uint64_t sequence = result.sources[i].stream_first; sequence < result.sources[i].stream_end;
                 ++sequence)
            {
                const auto found = source.staged.find(sequence);
                if (found == source.staged.end())
                {
                    return missing_message{ .source = order[i], .sequence = sequence };
                }
                if (const auto step = step_of(found->second.message); step && *step != result.step_index)
                {
                    log::get(logger_name)
                        ->warn(
                            "scene stream: dropped message {} of {}, which is step {}'s, not step {}'s",
                            sequence,
                            source_name(order[i]),
                            *step,
                            result.step_index);
                    source.staged.erase(found);
                    return missing_message{ .source = order[i], .sequence = sequence };
                }
            }
        }
        return std::nullopt;
    }

    result<commit_state> scene_stream::check(
        const protocol::world::step_result& result, const clock::time_point reply_at, const clock::time_point now)
    {
        drain();
        const auto order = validate(result);
        if (!order)
        {
            return std::unexpected{ order.error() };
        }
        const bool missing = first_missing(result, *order).has_value();
        if (!missing && (options_.condition == nullptr || options_.condition->complete(result)))
        {
            return commit_state::complete;
        }
        if (missing)
        {
            const auto of_step = [&](const damage& found)
            {
                const auto position = std::ranges::find(*order, found.source);
                return position != order->end() &&
                       (!found.sequence ||
                        *found.sequence <
                            result.sources[static_cast<std::size_t>(position - order->begin())].stream_end);
            };
            if (const auto found = std::ranges::find_if(damage_, of_step); found != damage_.end())
            {
                std::string message = std::move(found->message);
                damage_.erase(found);
                return invalid(std::move(message));
            }
        }
        auto latest = std::max(reply_at, last_arrival());
        if (options_.condition != nullptr)
        {
            latest = std::max(latest, options_.condition->last_arrival());
        }
        return now - latest >= options_.communication_timeout ? commit_state::incomplete : commit_state::waiting;
    }

    result<std::vector<stream_message>> scene_stream::take(const protocol::world::step_result& result)
    {
        drain();
        const auto order = validate(result);
        if (!order)
        {
            return std::unexpected{ order.error() };
        }
        if (const auto missing = first_missing(result, *order))
        {
            return invalid(
                std::format(
                    "step {}: message {} of {} hasn't arrived",
                    result.step_index,
                    missing->sequence,
                    source_name(missing->source)));
        }
        if (options_.condition != nullptr && !options_.condition->complete(result))
        {
            return invalid(std::format("step {}: samples the 3D view shows haven't arrived", result.step_index));
        }

        std::vector<stream_message> messages;
        for (std::size_t i = 0; i < order->size(); ++i)
        {
            source_state& source = sources_[(*order)[i]];
            const auto end = source.staged.lower_bound(result.sources[i].stream_end);
            for (auto staged = source.staged.lower_bound(result.sources[i].stream_first); staged != end; ++staged)
            {
                messages.push_back(
                    { .source = (*order)[i],
                      .sequence = staged->first,
                      .objects_of = staged->second.objects_of,
                      .message = std::move(staged->second.message),
                      .frame_hash = staged->second.frame_hash,
                      .frame_size = staged->second.frame_size });
            }
            source.staged.erase(source.staged.begin(), end);
            source.next = result.sources[i].stream_end;
        }
        std::erase_if(
            damage_,
            [&](const damage& found) { return !found.sequence || *found.sequence < sources_[found.source].next; });
        return messages;
    }

    std::string scene_stream::describe_missing(const protocol::world::step_result& result)
    {
        drain();
        const auto order = validate(result);
        if (!order)
        {
            return order.error().message;
        }
        if (const auto missing = first_missing(result, *order))
        {
            return std::format("message {} of {}", missing->sequence, source_name(missing->source));
        }
        if (options_.condition != nullptr && !options_.condition->complete(result))
        {
            return options_.condition->describe_missing(result);
        }
        return {};
    }

    std::string_view scene_stream::source_name(const std::size_t source) const noexcept
    {
        return source == 0 ? std::string_view{ "world" } : std::string_view{ sources_[source].id };
    }
} // namespace avis::workbench::simulation
