#include "world/actors.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;

        protocol::entity_id world_entity(const std::uint64_t local) noexcept
        {
            return protocol::make_entity_id(protocol::entity_source::world, 0, local);
        }

        std::string_view class_name_of(const world_asset::class_table& classes, const world_asset::class_id id)
        {
            const world_asset::class_info* info = classes.find(id);
            return info != nullptr ? info->name : std::string_view{ "unknown" };
        }

        // The box colours by origin: for the eye only (02 §6.2)
        protocol::color color_of(const actor_origin origin) noexcept
        {
            switch (origin)
            {
            case actor_origin::recorded:
                return { .r = 255, .g = 160, .b = 40, .a = 255 };
            case actor_origin::stationary:
                return { .r = 150, .g = 150, .b = 160, .a = 255 };
            case actor_origin::added:
                return { .r = 80, .g = 160, .b = 255, .a = 255 };
            }
            return {};
        }
    } // namespace

    actor_track_player::actor_track_player(
        const world_asset::actor_set* world_actors,
        const std::span<const placed_actor> added,
        const geo::run_frame& frame,
        const actor_settings& settings,
        const world_asset::class_table& classes) :
        group_{ world_entity(settings.first_entity_local) }
    {
        std::uint64_t local = settings.first_entity_local + 1;
        const auto box = [&](const world_asset::actor_box& from, const actor_origin origin)
        {
            world_actor actor{ .entity = world_entity(local++),
                               .origin = origin,
                               .actor_class = from.actor_class,
                               .class_name = class_name_of(classes, from.actor_class),
                               .extent = from.extent,
                               .height_offset_m = from.height_offset_m,
                               .height_offset_large = from.height_offset_large,
                               .track_id = from.track_id };
            actor.name = std::format("{} {}", actor.class_name, from.track_id);
            return actor;
        };

        if (world_actors != nullptr && settings.recorded)
        {
            for (const world_asset::recorded_actor& recorded : world_actors->recorded)
            {
                world_actor actor = box(recorded, actor_origin::recorded);
                world_asset::recorded_actor in_run = world_asset::to_run_frame(recorded, frame);
                actor.track = std::move(in_run.track);
                for (world_asset::track_sample& sample : actor.track)
                {
                    sample.time_ns -= settings.window_start_ns;
                }
                actors_.push_back(std::move(actor));
            }
        }
        if (world_actors != nullptr && settings.stationary)
        {
            for (const world_asset::stationary_actor& stationary : world_actors->stationary)
            {
                world_actor actor = box(stationary, actor_origin::stationary);
                actor.source_drive = stationary.source_drive;
                if (stationary.source_drive != 0)
                {
                    actor.name = std::format("{} (drive {})", actor.name, stationary.source_drive);
                }
                actor.pose = world_asset::to_run_frame(stationary, frame).pose;
                actors_.push_back(std::move(actor));
            }
        }
        for (std::size_t i = 0; i < added.size(); ++i)
        {
            const placed_actor& from = added[i];
            world_actor actor{ .entity = world_entity(local++),
                               .origin = actor_origin::added,
                               .actor_class = from.actor_class,
                               .class_name = class_name_of(classes, from.actor_class),
                               .extent = from.extent,
                               .height_offset_m = from.height_offset_m,
                               .height_offset_large = std::abs(static_cast<double>(from.height_offset_m)) >
                                                      world_asset::height_offset_flag_m,
                               .pose = from.pose };
            actor.name = std::format("{} (added {})", actor.class_name, i);
            actors_.push_back(std::move(actor));
        }
        next_local_ = local;
    }

    bool actor_track_player::present(const std::size_t actor, const std::int64_t t_ns) const noexcept
    {
        const world_actor& a = actors_[actor];
        if (a.origin != actor_origin::recorded)
        {
            return true;
        }
        return !a.track.empty() && t_ns >= a.track.front().time_ns && t_ns <= a.track.back().time_ns;
    }

    std::vector<actor_state> actor_track_player::at(const std::int64_t t_ns) const
    {
        std::vector<actor_state> states;
        states.reserve(actors_.size());
        for (std::size_t i = 0; i < actors_.size(); ++i)
        {
            const world_actor& actor = actors_[i];
            if (actor.origin != actor_origin::recorded)
            {
                states.push_back({ .actor = i, .entity = actor.entity, .pose = actor.pose });
                continue;
            }
            if (std::optional<geo::rigid_transform> pose = world_asset::pose_at(actor.track, t_ns))
            {
                states.push_back({ .actor = i, .entity = actor.entity, .pose = *pose });
            }
        }
        return states;
    }

    std::optional<std::pair<std::int64_t, std::int64_t>> actor_track_player::recorded_span() const noexcept
    {
        std::optional<std::pair<std::int64_t, std::int64_t>> span;
        for (const world_actor& actor : actors_)
        {
            if (actor.origin != actor_origin::recorded || actor.track.empty())
            {
                continue;
            }
            const std::int64_t first = actor.track.front().time_ns;
            const std::int64_t last = actor.track.back().time_ns;
            span = span ? std::pair{ std::min(span->first, first), std::max(span->second, last) } :
                          std::pair{ first, last };
        }
        return span;
    }

    actor_motion motion_of(const world_actor& actor, const std::int64_t t_ns)
    {
        constexpr std::int64_t reach_ns = 100'000'000;
        if (actor.track.size() < 2)
        {
            return {};
        }
        const std::int64_t first = actor.track.front().time_ns;
        const std::int64_t last = actor.track.back().time_ns;
        const std::int64_t now_ns = std::clamp(t_ns, first, last);
        const std::int64_t before_ns = std::max(first, now_ns - reach_ns);
        const std::int64_t after_ns = std::min(last, now_ns + reach_ns);
        const auto before = world_asset::pose_at(actor.track, before_ns);
        const auto now = world_asset::pose_at(actor.track, now_ns);
        const auto after = world_asset::pose_at(actor.track, after_ns);
        if (!before || !now || !after)
        {
            return {};
        }
        const double to_now = static_cast<double>(now_ns - before_ns) * 1e-9;
        const double from_now = static_cast<double>(after_ns - now_ns) * 1e-9;
        actor_motion motion;
        motion.velocity = (after->translation - before->translation) / (to_now + from_now);
        if (to_now > 0.0 && from_now > 0.0)
        {
            const Eigen::Vector3d arriving = (now->translation - before->translation) / to_now;
            const Eigen::Vector3d leaving = (after->translation - now->translation) / from_now;
            motion.acceleration = (leaving - arriving) / (0.5 * (to_now + from_now));
        }
        return motion;
    }

    network::protocol::entity_operation actors_group_operation(const actor_track_player& player)
    {
        return { .kind = protocol::entity_operation_kind::create,
                 .entity = player.group_entity(),
                 .parent = protocol::no_entity,
                 .name = "actors",
                 .category = protocol::entity_category::group };
    }

    network::protocol::entity_operation
        actor_operation(const actor_track_player& player, const world_actor& actor, const geo::rigid_transform& pose)
    {
        return { .kind = protocol::entity_operation_kind::create,
                 .entity = actor.entity,
                 .parent = player.group_entity(),
                 .name = actor.name,
                 .category = protocol::entity_category::actor,
                 .flags = protocol::entity_flags::pickable,
                 .display = { .shape = protocol::display_shape::box,
                              .extent = actor.extent,
                              .color = color_of(actor.origin) },
                 .local_pose = to_protocol(pose) }; // the group keeps an identity pose
    }

    network::protocol::pose to_protocol(const geo::rigid_transform& pose)
    {
        return { .position = pose.translation, .orientation = pose.rotation.cast<float>() };
    }
} // namespace avis::world
