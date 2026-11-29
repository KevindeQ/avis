#include "world/world_state.h"

#include "avis/geo/frames.h"
#include "avis/world_asset/world_asset_pack.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        // How large a sensor is drawn: its real range would dwarf its vehicle (sensor.* has the real one)
        constexpr float sensor_axes_m = 0.3F;
        constexpr float frustum_range_m = 3.0F;
        constexpr protocol::color sensor_color{ .r = 240, .g = 220, .b = 90, .a = 255 };
        constexpr protocol::color route_color{ .r = 60, .g = 200, .b = 170, .a = 255 };
        constexpr protocol::color bounds_color{ .r = 130, .g = 130, .b = 140, .a = 255 };
        constexpr float route_width_px = 2.0F;

        protocol::property_entry text(std::string key, std::string value)
        {
            return { .key = std::move(key), .value = { .value = std::move(value) }, .unit = {} };
        }

        protocol::property_entry number(std::string key, const double value, std::string unit = {})
        {
            return { .key = std::move(key), .value = { .value = value }, .unit = std::move(unit) };
        }

        protocol::property_entry integer(std::string key, const std::int64_t value, std::string unit = {})
        {
            return { .key = std::move(key), .value = { .value = value }, .unit = std::move(unit) };
        }

        std::string_view name_of(const actor_origin origin) noexcept
        {
            switch (origin)
            {
            case actor_origin::recorded:
                return "recorded";
            case actor_origin::stationary:
                return "stationary";
            case actor_origin::added:
                return "added";
            }
            return "unknown";
        }

        std::string_view name_of(const wh::sensor_kind kind) noexcept
        {
            switch (kind)
            {
            case wh::sensor_kind::camera:
                return "camera";
            case wh::sensor_kind::lidar:
                return "lidar";
            case wh::sensor_kind::gnss_imu:
                return "gnss_imu";
            }
            return "unknown";
        }

        entity_description vehicle_description(const wired_host& host)
        {
            entity_description description;
            description.create = { .kind = protocol::entity_operation_kind::create,
                                   .entity = host.host->vehicle,
                                   .parent = protocol::no_entity,
                                   .name = host.host->request.host_id + " vehicle",
                                   .category = protocol::entity_category::vehicle,
                                   .flags = protocol::entity_flags::primary | protocol::entity_flags::pickable,
                                   .local_pose = host.host->initial_state.pose };
            if (host.vehicle != nullptr)
            {
                const registered_vehicle& vehicle = *host.vehicle;
                const scene::aabb& bounds =
                    vehicle.display_bounds ? *vehicle.display_bounds : vehicle.contact_mesh.bounds;
                description.create.display = { .shape = protocol::display_shape::mesh_asset,
                                               .extent = bounds.empty() ? Eigen::Vector3f{ Eigen::Vector3f::Zero() } :
                                                                          bounds.maximum - bounds.minimum,
                                               .mesh_hash = vehicle.display_hash };
            }
            return description;
        }

        entity_description route_description(const run_route& route)
        {
            return {
                .create = route_operation(route),
                .geometry = line_chunks(
                    route.route.points,
                    { .color = route_color, .line_width = route_width_px, .draw_layer = protocol::draw_layer::overlay })
            };
        }

        entity_description actor_description(const actor_track_player& player, const world_actor& actor)
        {
            return { .create = actor_operation(player, actor, actor.pose),
                     .properties = { text("actor.class", std::string{ actor.class_name }),
                                     number("actor.height_offset", static_cast<double>(actor.height_offset_m), "m"),
                                     text("actor.origin", std::string{ name_of(actor.origin) }) } };
        }

        entity_description bounds_description(const scene::aabb& bounds, const protocol::entity_id entity)
        {
            protocol::geometry_chunk box{ .topology = protocol::geometry_topology::lines,
                                          .origin = bounds.minimum.cast<double>(),
                                          .indices = std::vector<std::uint32_t>{},
                                          .style = { .color = bounds_color } };
            const Eigen::Vector3f extent = bounds.maximum - bounds.minimum;
            for (std::uint32_t corner = 0; corner < 8; ++corner)
            {
                box.positions.emplace_back(
                    (corner & 1U) != 0 ? extent.x() : 0.0F,
                    (corner & 2U) != 0 ? extent.y() : 0.0F,
                    (corner & 4U) != 0 ? extent.z() : 0.0F);
                for (std::uint32_t axis = 0; axis < 3; ++axis)
                {
                    if ((corner & (1U << axis)) == 0)
                    {
                        box.indices->push_back(corner);
                        box.indices->push_back(corner | (1U << axis));
                    }
                }
            }
            entity_description description;
            description.create = { .kind = protocol::entity_operation_kind::create,
                                   .entity = entity,
                                   .parent = protocol::no_entity,
                                   .name = "world bounds",
                                   .category = protocol::entity_category::geometry };
            description.geometry.push_back(std::move(box));
            return description;
        }

        // What the sensor delivers, in key order
        std::vector<protocol::property_entry> sensor_properties(const run_sensor& sensor)
        {
            std::vector<protocol::property_entry> properties;
            properties.push_back(text("sensor.kind", std::string{ name_of(sensor.kind) }));
            properties.push_back(text("sensor.model", sensor.model));
            properties.push_back(number("sensor.rate", sensor.schedule.rate_hz(), "Hz"));
            if (sensor.radius_m)
            {
                properties.push_back(number("sensor.range", *sensor.radius_m, "m"));
            }
            if (sensor.calibration)
            {
                const wh::camera_calibration& c = *sensor.calibration;
                const bool mei = c.model == wh::camera_model::mei;
                properties.push_back(integer("sensor.resolution.width", c.width, "px"));
                properties.push_back(integer("sensor.resolution.height", c.height, "px"));
                properties.push_back(text("sensor.intrinsics.model", mei ? "mei" : "pinhole"));
                properties.push_back(number("sensor.intrinsics.fx", c.fx, "px"));
                properties.push_back(number("sensor.intrinsics.fy", c.fy, "px"));
                properties.push_back(number("sensor.intrinsics.cx", c.cx, "px"));
                properties.push_back(number("sensor.intrinsics.cy", c.cy, "px"));
                if (mei)
                {
                    properties.push_back(number("sensor.intrinsics.xi", c.xi));
                }
                properties.push_back(number("sensor.distortion.k1", c.k1));
                properties.push_back(number("sensor.distortion.k2", c.k2));
                if (!mei)
                {
                    properties.push_back(number("sensor.distortion.k3", c.k3));
                }
                properties.push_back(number("sensor.distortion.p1", c.p1));
                properties.push_back(number("sensor.distortion.p2", c.p2));
            }
            std::ranges::sort(properties, {}, &protocol::property_entry::key);
            return properties;
        }

        entity_description
            sensor_description(const wired_host& host, const run_sensor& sensor, const protocol::entity_id entity)
        {
            const bool on_vehicle = sensor.pose_binding == wh::pose_binding::vehicle;
            entity_description description;
            description.create = { .kind = protocol::entity_operation_kind::create,
                                   .entity = entity,
                                   .parent = on_vehicle ? host.host->vehicle : protocol::no_entity,
                                   .name = on_vehicle ? sensor.name :
                                                        std::format("{} {}", host.host->request.host_id, sensor.name),
                                   .category = protocol::entity_category::sensor,
                                   .flags = protocol::entity_flags::pickable,
                                   .local_pose = sensor.mount };
            protocol::display_description& display = description.create.display;
            display.color = sensor_color;
            if (sensor.kind == wh::sensor_kind::camera && sensor.calibration)
            {
                const view_angles angles = angles_of(*sensor.calibration);
                display.shape = protocol::display_shape::frustum;
                display.horizontal_fov = angles.horizontal;
                display.vertical_fov = angles.vertical;
                display.range = frustum_range_m;
            }
            else
            {
                display.shape = protocol::display_shape::axes;
                display.extent = Eigen::Vector3f::Constant(sensor_axes_m);
            }
            description.properties = sensor_properties(sensor);
            return description;
        }

        // One entry per stored mesh (the index's, sorted by tile id), each with its own LOD, origin and bounds
        protocol::world_tiles tile_list(const loaded_run& run)
        {
            protocol::world_tiles tiles{ .sun = run.sun };
            if (!run.pack)
            {
                return tiles;
            }
            const world_asset::tile_index& index = run.pack->index();
            std::map<std::uint64_t, geo::cell_id> anchors;
            tiles.tiles.reserve(index.size());
            for (std::size_t i = 0; i < index.size(); ++i)
            {
                const world_asset::tile_entry entry = index.at(i);
                anchors.emplace(entry.anchor.value(), entry.anchor);
                const Eigen::Vector3d minimum = entry.origin + entry.aabb_min.cast<double>();
                const Eigen::Vector3d maximum = entry.origin + entry.aabb_max.cast<double>();
                tiles.tiles.push_back(
                    { .tile_id = entry.tile.value(),
                      .anchor_cell = entry.anchor.value(),
                      .lods = { { .lod = entry.lod, .hash = entry.gltf_hash } },
                      .origin = entry.origin,
                      .bounds_min = minimum.cast<float>(),
                      .bounds_max = maximum.cast<float>() });
            }
            for (const auto& [value, anchor] : anchors)
            {
                const geo::rigid_transform to_run = geo::anchor_to_run(anchor, run.frame.anchor);
                tiles.anchors.push_back(
                    { .anchor_cell = value, .translation = to_run.translation, .rotation = to_run.rotation });
            }
            return tiles;
        }

        std::shared_ptr<const entity_description> shared(entity_description description)
        {
            return std::make_shared<const entity_description>(std::move(description));
        }
    } // namespace

    world_state::world_state(const wired_run& wired)
    {
        const loaded_run& run = *wired.run;
        const auto entity = [](const std::uint64_t local)
        { return protocol::make_entity_id(protocol::entity_source::world, 0, local); };

        for (const wired_host& host : wired.hosts)
        {
            vehicles_.push_back(shared(vehicle_description(host)));
        }
        for (const run_route& route : run.routes)
        {
            fixed_.push_back(shared(route_description(route)));
        }
        fixed_.push_back(shared({ .create = actors_group_operation(run.actors) }));
        for (const world_actor& actor : run.actors.actors())
        {
            actors_.push_back(shared(actor_description(run.actors, actor)));
        }
        std::uint64_t local = run.next_entity_local;
        if (run.pack)
        {
            if (const scene::aabb bounds = world_asset::world_bounds(*run.pack, run.frame); !bounds.empty())
            {
                fixed_.push_back(shared(bounds_description(bounds, entity(local++))));
            }
        }
        for (const wired_host& host : wired.hosts)
        {
            for (const run_sensor& sensor : host.sensors)
            {
                fixed_.push_back(shared(sensor_description(host, sensor, entity(local++))));
            }
        }
        tiles_ = std::make_shared<const protocol::world_tiles>(tile_list(run));
    }

    std::vector<entity_at> world_state::entities(const composed_state& state) const
    {
        std::vector<entity_at> entities;
        entities.reserve(vehicles_.size() + fixed_.size() + state.actors.size());
        for (std::size_t i = 0; i < vehicles_.size() && i < state.vehicles.size(); ++i)
        {
            entities.push_back({ .description = vehicles_[i], .local_pose = state.vehicles[i].state.pose });
        }
        for (const auto& description : fixed_)
        {
            entities.push_back({ .description = description, .local_pose = description->create.local_pose });
        }
        for (const actor_state& actor : state.actors)
        {
            if (actor.actor < actors_.size())
            {
                entities.push_back({ .description = actors_[actor.actor], .local_pose = to_protocol(actor.pose) });
            }
        }
        std::ranges::sort(entities, {}, &entity_at::id);
        return entities;
    }

    std::vector<protocol::geometry_chunk> line_chunks(
        const std::span<const Eigen::Vector3d> points,
        const protocol::geometry_style& style,
        const std::size_t vertices)
    {
        std::vector<protocol::geometry_chunk> chunks;
        const std::size_t most = std::max<std::size_t>(vertices, 2);
        for (std::size_t first = 0; first + 1 < points.size(); first += most - 1)
        {
            protocol::geometry_chunk chunk{ .chunk = static_cast<std::uint32_t>(chunks.size()),
                                            .topology = protocol::geometry_topology::line_strip,
                                            .origin = points[first],
                                            .style = style };
            const std::size_t end = std::min(points.size(), first + most);
            chunk.positions.reserve(end - first);
            for (std::size_t i = first; i < end; ++i)
            {
                chunk.positions.emplace_back((points[i] - points[first]).cast<float>());
            }
            chunks.push_back(std::move(chunk));
        }
        return chunks;
    }

    view_angles angles_of(const wh::camera_calibration& calibration) noexcept
    {
        // The angle from the optical axis of an undistorted image coordinate m ≥ 0: pinhole m = tan θ; mei
        // m = sin θ / (cos θ + ξ), solved for the ray on the unit sphere
        const auto angle = [&calibration](const double m)
        {
            if (calibration.model == wh::camera_model::pinhole)
            {
                return std::atan(m);
            }
            const double xi = calibration.xi;
            const double root = std::sqrt(std::max(0.0, 1.0 + (1.0 - xi * xi) * m * m));
            const double scale = (xi + root) / (1.0 + m * m);
            return std::atan2(scale * m, scale - xi);
        };
        // The two sides of the image from the principal point
        const auto across = [&angle](const double size, const double focal, const double centre)
        {
            if (!(focal > 0.0))
            {
                return 0.0F;
            }
            const double sum = angle(std::max(0.0, centre) / focal) + angle(std::max(0.0, size - centre) / focal);
            return static_cast<float>(std::min(sum, 170.0 / 180.0 * std::numbers::pi));
        };
        return { .horizontal = across(calibration.width, calibration.fx, calibration.cx),
                 .vertical = across(calibration.height, calibration.fy, calibration.cy) };
    }
} // namespace avis::world
