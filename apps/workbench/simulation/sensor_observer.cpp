#include "simulation/sensor_observer.h"

#include "avis/detail/check.h"
#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/sensor.h"
#include "avis/simulation/run_file_hash.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace world_host = network::protocol::world_host;
        using namespace avis::scene::components;

        constexpr const char* logger_name = "workbench";

        error invalid(std::string message)
        {
            return network::make_error(network::protocol_error_kind::invalid_value, std::move(message));
        }

        const identity* identity_of(const scene::scene& scene, const scene::entity entity)
        {
            return scene.registry().try_get<identity>(entity);
        }

        // The World's vehicle of the host: `{host_id} vehicle` (05 §9's names)
        std::optional<scene::entity> find_vehicle(const scene::scene& scene, const std::string_view host_id)
        {
            const std::string name = std::format("{} vehicle", host_id);
            for (const auto [entity, id] : scene.registry().view<const identity>().each())
            {
                if (id.category == scene::entity_category::vehicle && id.name == name)
                {
                    return entity;
                }
            }
            return std::nullopt;
        }

        // The sensor entity of the host's subscription: named after it under the host's vehicle, or `{host_id} {name}`
        // at the root for a world-bound one
        std::optional<scene::entity>
            find_sensor(const scene::scene& scene, const std::string_view host_id, const std::string_view name)
        {
            const std::string root_name = std::format("{} {}", host_id, name);
            const std::string vehicle_name = std::format("{} vehicle", host_id);
            for (const auto [entity, id, kind] : scene.registry().view<const identity, const sensor>().each())
            {
                if (id.name == root_name && scene.parent_id(entity) == 0)
                {
                    return entity;
                }
                if (id.name != name)
                {
                    continue;
                }
                const auto parent = scene.find(scene.parent_id(entity));
                const identity* parent_id = parent ? identity_of(scene, *parent) : nullptr;
                if (parent_id != nullptr && parent_id->name == vehicle_name)
                {
                    return entity;
                }
            }
            return std::nullopt;
        }

        result<lidar_sweep> sweep_of(const world_host::lidar_points& points)
        {
            auto positions = world_host::decode_positions(points);
            if (!positions)
            {
                return std::unexpected{ std::move(positions).error() };
            }
            lidar_sweep sweep{ .capture_time = avis::simulation::simulation_duration{ points.header.capture_time_ns },
                               .sensor_position = points.header.sensor_pose.position,
                               .sensor_orientation = points.header.sensor_pose.orientation,
                               .positions = std::move(*positions),
                               .intensity = points.intensity,
                               .ring = points.ring };
            sweep.colors.reserve(points.colors.size());
            for (const protocol::color& color : points.colors)
            {
                sweep.colors.push_back({ color.r, color.g, color.b, color.a });
            }
            sweep.labels = points.labels;
            return sweep;
        }

        // ---- the objects' boxes

        constexpr std::array<std::uint8_t, 4> color_of(const world_host::object_origin origin) noexcept
        {
            switch (origin)
            {
            case world_host::object_origin::recorded_actor:
                return { 255, 200, 40, 255 };
            case world_host::object_origin::stationary_actor:
                return { 190, 190, 190, 255 };
            case world_host::object_origin::hosted_vehicle:
                return { 80, 200, 255, 255 };
            }
            return { 255, 255, 255, 255 };
        }

        // One lines chunk with every box; positions relative to the first box's centre
        geometry_chunk boxes_chunk(std::span<const world_host::ideal_object* const> objects)
        {
            geometry_chunk chunk{ .id = 0, .topology = geometry_topology::lines };
            chunk.style.lit = false;
            chunk.style.line_width = 2.0f;
            if (objects.empty())
            {
                return chunk;
            }
            chunk.origin = objects.front()->centre;
            chunk.positions.reserve(objects.size() * 8);
            chunk.colors.reserve(objects.size() * 8);
            chunk.indices.reserve(objects.size() * 24);
            for (const world_host::ideal_object* object : objects)
            {
                const auto base = static_cast<std::uint32_t>(chunk.positions.size());
                const Eigen::Vector3f centre = (object->centre - chunk.origin).cast<float>();
                const Eigen::Matrix3f rotation = Eigen::AngleAxisf{ object->yaw, Eigen::Vector3f::UnitZ() }.matrix();
                const Eigen::Vector3f half = object->extent * 0.5f;
                for (std::uint32_t corner = 0; corner < 8; ++corner)
                {
                    const Eigen::Vector3f offset{ (corner & 1U) != 0 ? half.x() : -half.x(),
                                                  (corner & 2U) != 0 ? half.y() : -half.y(),
                                                  (corner & 4U) != 0 ? half.z() : -half.z() };
                    chunk.positions.push_back(centre + rotation * offset);
                    chunk.colors.push_back(color_of(object->origin_type));
                }
                for (std::uint32_t corner = 0; corner < 8; ++corner)
                {
                    for (std::uint32_t axis = 0; axis < 3; ++axis)
                    {
                        if ((corner & (1U << axis)) == 0)
                        {
                            chunk.indices.push_back(base + corner);
                            chunk.indices.push_back(base + (corner | (1U << axis)));
                        }
                    }
                }
            }
            return chunk;
        }
    } // namespace

    std::optional<scene::entity>
        find_sensor_entity(const scene::scene& scene, const std::string_view host_id, const std::string_view name)
    {
        return find_sensor(scene, host_id, name);
    }

    sensor_observer::sensor_observer(
        network::session* const session, std::vector<std::string> host_ids, sensor_observer_options options) :
        session_{ session },
        options_{ std::move(options) }
    {
        hosts_.reserve(host_ids.size());
        for (std::string& id : host_ids)
        {
            hosts_.push_back({ .id = std::move(id), .helpers = { entt::null, entt::null } });
        }
    }

    sensor_observer::~sensor_observer()
    {
        for (lidar_state& lidar : lidars_)
        {
            unsubscribe(lidar);
        }
    }

    void sensor_observer::begin_run(scene::scene& scene)
    {
        for (lidar_state& lidar : lidars_)
        {
            unsubscribe(lidar);
        }
        lidars_.clear();
        {
            const std::scoped_lock lock{ mutex_ };
            arrived_.clear();
        }
        for (host_state& host : hosts_)
        {
            host.records.clear();
            remove_objects(scene, host);
        }
    }

    result<void>
        sensor_observer::set_sensors(const std::size_t host, std::span<const protocol::host::loaded_sensor> sensors)
    {
        if (!AVIS_CHECK(logger_name, host < hosts_.size(), "sensor_observer: a host that isn't one"))
        {
            return {};
        }
        for (lidar_state& lidar : lidars_)
        {
            if (lidar.host == host)
            {
                unsubscribe(lidar);
            }
        }
        std::erase_if(lidars_, [host](const lidar_state& lidar) { return lidar.host == host; });

        result<void> outcome;
        for (const protocol::host::loaded_sensor& loaded : sensors)
        {
            if (loaded.kind != world_host::sensor_kind::lidar)
            {
                continue;
            }
            const auto choice = choices_.find(std::pair{ host, loaded.name });
            lidar_state& lidar = lidars_.emplace_back();
            lidar.host = host;
            lidar.sensor_id = loaded.sensor_id;
            lidar.name = loaded.name;
            lidar.key = loaded.key;
            lidar.shown = choice != choices_.end() && choice->second;
            if (lidar.shown)
            {
                if (auto subscribed = subscribe(lidar); !subscribed && outcome)
                {
                    outcome = std::move(subscribed);
                }
            }
        }
        return outcome;
    }

    std::vector<observed_lidar> sensor_observer::lidars() const
    {
        std::vector<observed_lidar> list;
        list.reserve(lidars_.size());
        for (const lidar_state& lidar : lidars_)
        {
            list.push_back(
                { .host = lidar.host, .sensor_id = lidar.sensor_id, .name = lidar.name, .shown = lidar.shown });
        }
        return list;
    }

    bool sensor_observer::show(
        scene::scene& scene,
        const std::size_t host,
        const std::string_view name,
        const bool shown,
        const std::uint64_t first_held)
    {
        if (!AVIS_CHECK(logger_name, host < hosts_.size(), "sensor_observer: a host that isn't one"))
        {
            return false;
        }
        choices_.insert_or_assign(std::pair{ host, std::string{ name } }, shown);
        lidar_state* lidar = find(host, name);
        if (lidar == nullptr)
        {
            return false;
        }
        if (shown)
        {
            if (!lidar->shown || lidar->token == 0)
            {
                lidar->first_held = first_held;
                if (auto subscribed = subscribe(*lidar); !subscribed)
                {
                    log::get(logger_name)
                        ->warn(
                            "Can't show {}'s lidar '{}': {}", hosts_[host].id, lidar->name, subscribed.error().message);
                    return false;
                }
            }
            lidar->shown = true;
            return true;
        }
        lidar->shown = false;
        unsubscribe(*lidar);
        if (const auto entity = find_sensor(scene, hosts_[host].id, lidar->name);
            entity && scene.registry().all_of<lidar_points>(*entity))
        {
            scene.registry().patch<lidar_points>(*entity, [](lidar_points& points) { points.sweeps.clear(); });
        }
        return true;
    }

    bool sensor_observer::shown(const std::size_t host, const std::string_view name) const
    {
        const lidar_state* lidar = find(host, name);
        if (lidar != nullptr)
        {
            return lidar->shown;
        }
        const auto choice = choices_.find(std::pair{ host, std::string{ name } });
        return choice != choices_.end() && choice->second;
    }

    void sensor_observer::receive(
        const std::size_t host, const std::uint32_t sensor_id, std::span<const std::byte> frame)
    {
        std::uint64_t token = 0;
        {
            const std::scoped_lock lock{ mutex_ };
            if (const auto found = tokens_.find(std::pair{ host, sensor_id }); found != tokens_.end())
            {
                token = found->second;
            }
        }
        if (token != 0)
        {
            receive_token(token, frame);
        }
    }

    void sensor_observer::receive_token(const std::uint64_t token, const std::span<const std::byte> frame)
    {
        const auto header = network::decode_header(frame);
        arrived_sample sample{ .token = token,
                               .sequence = header ? header->sequence : 0,
                               .header_ok = header.has_value(),
                               .frame = network::message_buffer::copy_of(frame) };
        {
            const std::scoped_lock lock{ mutex_ };
            const bool live =
                std::ranges::any_of(tokens_, [token](const auto& entry) { return entry.second == token; });
            if (!live)
            {
                return;
            }
            arrived_.push_back(std::move(sample));
        }
        last_arrival_.store(clock::now().time_since_epoch().count(), std::memory_order_release);
        if (options_.arrived)
        {
            options_.arrived();
        }
    }

    void sensor_observer::drain()
    {
        std::vector<arrived_sample> arrived;
        {
            const std::scoped_lock lock{ mutex_ };
            arrived.swap(arrived_);
        }
        for (arrived_sample& sample : arrived)
        {
            const auto lidar =
                std::ranges::find_if(lidars_, [&](const lidar_state& found) { return found.token == sample.token; });
            if (lidar == lidars_.end())
            {
                continue; // hidden or reloaded since
            }
            if (!sample.header_ok)
            {
                log::get(logger_name)
                    ->warn(
                        "A sample of {}'s lidar '{}' whose header can't be read", hosts_[lidar->host].id, lidar->name);
                continue;
            }
            if (sample.sequence < lidar->next)
            {
                continue; // a retry's duplicate of a sample taken already
            }
            staged_sample staged{ .frame_hash = avis::simulation::content_hash(sample.frame.span()),
                                  .frame_size = sample.frame.span().size() };
            if (auto decoded = network::decode_message<world_host::lidar_points>(sample.frame.span()))
            {
                if (decoded->second.header.sensor_id == lidar->sensor_id)
                {
                    staged.points = std::move(decoded->second);
                }
                else
                {
                    staged.problem = std::format("it's of sensor {}", decoded->second.header.sensor_id);
                }
            }
            else
            {
                staged.problem = std::move(decoded).error().message;
            }
            lidar->staged.insert_or_assign(sample.sequence, std::move(staged));
        }
    }

    sensor_observer::lidar_state* sensor_observer::find(const std::size_t host, const std::string_view name)
    {
        const auto found = std::ranges::find_if(
            lidars_, [&](const lidar_state& lidar) { return lidar.host == host && lidar.name == name; });
        return found != lidars_.end() ? &*found : nullptr;
    }

    const sensor_observer::lidar_state* sensor_observer::find(const std::size_t host, const std::string_view name) const
    {
        const auto found = std::ranges::find_if(
            lidars_, [&](const lidar_state& lidar) { return lidar.host == host && lidar.name == name; });
        return found != lidars_.end() ? &*found : nullptr;
    }

    result<void> sensor_observer::subscribe(lidar_state& lidar)
    {
        unsubscribe(lidar);
        const std::uint64_t token = next_token_++;
        {
            const std::scoped_lock lock{ mutex_ };
            tokens_.insert_or_assign(std::pair{ lidar.host, lidar.sensor_id }, token);
        }
        lidar.token = token;
        if (session_ == nullptr)
        {
            return {};
        }
        auto subscriber = session_->declare_subscriber(
            lidar.key, [this, token](const network::message_view sample) { receive_token(token, sample.payload()); });
        if (!subscriber)
        {
            unsubscribe(lidar);
            return std::unexpected{ std::move(subscriber).error() };
        }
        lidar.subscriber.emplace(std::move(*subscriber));
        return {};
    }

    void sensor_observer::unsubscribe(lidar_state& lidar)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            const auto found = tokens_.find(std::pair{ lidar.host, lidar.sensor_id });
            if (found != tokens_.end() && found->second == lidar.token)
            {
                tokens_.erase(found);
            }
        }
        lidar.token = 0;
        lidar.subscriber.reset(); // outside the lock: a handler may be waiting for it
        lidar.staged.clear();
    }

    const protocol::world::sensor_range* sensor_observer::range_of(
        const protocol::world::step_result& result, const host_state& host, const lidar_state& lidar)
    {
        const auto found = std::ranges::find_if(
            result.sensor_ranges,
            [&](const protocol::world::sensor_range& range)
            { return range.host_id == host.id && range.sensor_id == lidar.sensor_id; });
        return found != result.sensor_ranges.end() ? &*found : nullptr;
    }

    std::optional<std::uint64_t>
        sensor_observer::missing(const protocol::world::step_result& result, lidar_state& lidar)
    {
        if (!lidar.shown || lidar.token == 0 || result.step_index < lidar.first_held)
        {
            return std::nullopt;
        }
        const protocol::world::sensor_range* range = range_of(result, hosts_[lidar.host], lidar);
        if (range == nullptr)
        {
            return std::nullopt;
        }
        for (std::uint64_t sequence = std::max(range->first, lidar.next); sequence < range->end; ++sequence)
        {
            const auto staged = lidar.staged.find(sequence);
            if (staged == lidar.staged.end() || !staged->second.points)
            {
                return sequence;
            }
            if (staged->second.points->header.step_index != result.step_index)
            {
                lidar.staged.erase(staged); // a leftover of the run before
                return sequence;
            }
        }
        return std::nullopt;
    }

    bool sensor_observer::complete(const protocol::world::step_result& result)
    {
        drain();
        return std::ranges::none_of(lidars_, [&](lidar_state& lidar) { return missing(result, lidar).has_value(); });
    }

    sensor_observer::clock::time_point sensor_observer::last_arrival() const noexcept
    {
        return clock::time_point{ clock::duration{ last_arrival_.load(std::memory_order_acquire) } };
    }

    std::string sensor_observer::describe_missing(const protocol::world::step_result& result)
    {
        drain();
        for (lidar_state& lidar : lidars_)
        {
            if (const auto sequence = missing(result, lidar))
            {
                std::string text =
                    std::format("sample {} of {}'s lidar '{}'", *sequence, hosts_[lidar.host].id, lidar.name);
                if (const auto staged = lidar.staged.find(*sequence); staged != lidar.staged.end())
                {
                    text += std::format(", which can't be read: {}", staged->second.problem);
                }
                return text;
            }
        }
        return {};
    }

    std::vector<error> sensor_observer::apply(scene::scene& scene, const protocol::world::step_result& result)
    {
        drain();
        std::vector<error> problems;
        for (lidar_state& lidar : lidars_)
        {
            const protocol::world::sensor_range* range =
                lidar.token != 0 ? range_of(result, hosts_[lidar.host], lidar) : nullptr;
            if (range == nullptr)
            {
                continue;
            }
            const std::string_view host_id = hosts_[lidar.host].id;
            std::vector<lidar_sweep> sweeps;
            for (auto staged = lidar.staged.lower_bound(range->first);
                 staged != lidar.staged.end() && staged->first < range->end;
                 ++staged)
            {
                const auto& points = staged->second.points;
                if (!points)
                {
                    problems.push_back(invalid(
                        std::format(
                            "step {}: sample {} of {}'s lidar '{}' can't be read: {}",
                            result.step_index,
                            staged->first,
                            host_id,
                            lidar.name,
                            staged->second.problem)));
                    continue;
                }
                if (points->header.step_index != result.step_index)
                {
                    continue; // a leftover; the step went on without it
                }
                if (options_.committed)
                {
                    options_.committed(
                        { .host = lidar.host,
                          .sensor = lidar.name,
                          .sequence = staged->first,
                          .frame_hash = staged->second.frame_hash,
                          .frame_size = staged->second.frame_size });
                }
                if (points->header.status != world_host::sample_status::ok &&
                    points->header.status != world_host::sample_status::degraded)
                {
                    continue; // no points: the last sweep stays
                }
                auto sweep = sweep_of(*points);
                if (!sweep)
                {
                    problems.push_back(invalid(
                        std::format(
                            "step {}: sample {} of {}'s lidar '{}': {}",
                            result.step_index,
                            staged->first,
                            host_id,
                            lidar.name,
                            sweep.error().message)));
                    continue;
                }
                sweeps.push_back(std::move(*sweep));
            }
            lidar.staged.erase(lidar.staged.begin(), lidar.staged.lower_bound(range->end));
            lidar.next = std::max(lidar.next, range->end);
            if (sweeps.empty())
            {
                continue;
            }
            const auto entity = find_sensor(scene, host_id, lidar.name);
            if (!entity)
            {
                problems.push_back(invalid(
                    std::format(
                        "step {}: {}'s lidar '{}' has no sensor entity", result.step_index, host_id, lidar.name)));
                continue;
            }
            entt::registry& registry = scene.registry();
            if (!registry.all_of<lidar_points>(*entity))
            {
                registry.emplace<lidar_points>(*entity, lidar_points{ .retention = options_.retention });
            }
            registry.patch<lidar_points>(
                *entity,
                [&](lidar_points& points)
                {
                    for (lidar_sweep& sweep : sweeps)
                    {
                        points.push(std::move(sweep));
                    }
                });
        }
        return problems;
    }

    // ---- objects

    void sensor_observer::apply_objects(scene::scene& scene, const std::span<const committed_objects> records)
    {
        for (host_state& host : hosts_)
        {
            host.records.clear();
        }
        for (const committed_objects& record : records)
        {
            if (AVIS_CHECK(
                    logger_name, record.host < hosts_.size(), "sensor_observer: objects of a host that isn't one"))
            {
                hosts_[record.host].records.push_back(record.record);
            }
        }
        for (std::size_t host = 0; host < hosts_.size(); ++host)
        {
            if (hosts_[host].objects_shown)
            {
                draw_objects(scene, host);
            }
        }
    }

    void sensor_observer::show_objects(scene::scene& scene, const std::size_t host, const bool shown)
    {
        if (!AVIS_CHECK(logger_name, host < hosts_.size(), "sensor_observer: a host that isn't one"))
        {
            return;
        }
        hosts_[host].objects_shown = shown;
        if (shown)
        {
            draw_objects(scene, host);
        }
        else
        {
            remove_objects(scene, hosts_[host]);
        }
    }

    bool sensor_observer::objects_shown(const std::size_t host) const
    {
        return host < hosts_.size() && hosts_[host].objects_shown;
    }

    void sensor_observer::draw_objects(scene::scene& scene, const std::size_t index)
    {
        host_state& host = hosts_[index];
        std::array<std::vector<const world_host::ideal_object*>, 2> by_frame; // vehicle, run
        for (const world_host::ideal_objects_record& record : host.records)
        {
            if (record.reply.status != world_host::request_status::ok)
            {
                continue;
            }
            auto& objects = by_frame[record.request.frame == world_host::object_frame::run ? 1 : 0];
            for (const world_host::ideal_object& object : record.reply.objects)
            {
                objects.push_back(&object);
            }
        }

        const auto vehicle = find_vehicle(scene, host.id);
        for (std::size_t frame = 0; frame < by_frame.size(); ++frame)
        {
            scene::entity& helper = host.helpers[frame];
            if (helper != entt::null && !scene.alive(helper))
            {
                helper = entt::null;
            }
            if (helper == entt::null)
            {
                if (by_frame[frame].empty() || (frame == 0 && !vehicle))
                {
                    continue;
                }
                auto created = scene.create_entity(
                    { .name = std::format("{}{}", host.id, objects_helper_suffix),
                      .category = scene::entity_category::helper,
                      .parent = frame == 0 ? *vehicle : entt::null,
                      .represents = vehicle.value_or(entt::null) });
                if (!created)
                {
                    log::get(logger_name)->warn("Can't draw {}'s objects: {}", host.id, created.error().message);
                    continue;
                }
                helper = *created;
            }
            belief_geometry geometry;
            geometry.replace(boxes_chunk(by_frame[frame]));
            scene.registry().emplace_or_replace<belief_geometry>(helper, std::move(geometry));
        }
    }

    void sensor_observer::remove_objects(scene::scene& scene, host_state& host)
    {
        for (scene::entity& helper : host.helpers)
        {
            if (helper != entt::null && scene.alive(helper))
            {
                scene.destroy_entity(helper);
            }
            helper = entt::null;
        }
    }
} // namespace avis::workbench::simulation
