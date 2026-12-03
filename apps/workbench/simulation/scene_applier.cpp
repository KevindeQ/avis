#include "simulation/scene_applier.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/sensor.h"
#include "avis/scene/components/vehicle.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <format>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace protocol = network::protocol;
        using namespace avis::scene::components;
        using scene::entity;

        constexpr const char* logger_name = "workbench";

        scene::entity_category category_of(const protocol::entity_category category) noexcept
        {
            switch (category)
            {
            case protocol::entity_category::group:
                return scene::entity_category::group;
            case protocol::entity_category::vehicle:
                return scene::entity_category::vehicle;
            case protocol::entity_category::actor:
                return scene::entity_category::actor;
            case protocol::entity_category::sensor:
                return scene::entity_category::sensor;
            case protocol::entity_category::object:
                return scene::entity_category::object;
            case protocol::entity_category::geometry:
                return scene::entity_category::geometry;
            case protocol::entity_category::route:
                return scene::entity_category::route;
            }
            return scene::entity_category::group;
        }

        avis::flags<scene::streamed_entity_flags> flags_of(const protocol::entity_flags flags) noexcept
        {
            avis::flags<scene::streamed_entity_flags> made{ avis::empty };
            if (protocol::has_flag(flags, protocol::entity_flags::primary))
            {
                made |= scene::streamed_entity_flags::primary;
            }
            if (protocol::has_flag(flags, protocol::entity_flags::pickable))
            {
                made |= scene::streamed_entity_flags::pickable;
            }
            if (protocol::has_flag(flags, protocol::entity_flags::hidden_by_default))
            {
                made |= scene::streamed_entity_flags::hidden_by_default;
            }
            return made;
        }

        shape_kind shape_of(const protocol::display_shape shape) noexcept
        {
            switch (shape)
            {
            case protocol::display_shape::none:
                return shape_kind::none;
            case protocol::display_shape::box:
                return shape_kind::box;
            case protocol::display_shape::vehicle:
                return shape_kind::vehicle;
            case protocol::display_shape::mesh_asset:
                return shape_kind::mesh_asset;
            case protocol::display_shape::axes:
                return shape_kind::axes;
            case protocol::display_shape::frustum:
                return shape_kind::frustum;
            }
            return shape_kind::none;
        }

        scene::color color_of(const protocol::color color) noexcept
        {
            return scene::color::from_srgb8(std::bit_cast<std::array<std::uint8_t, 4>>(color));
        }

        scene::transform transform_of(const protocol::pose& pose)
        {
            return { .position = pose.position.cast<float>(), .rotation = pose.orientation.normalized() };
        }

        std::optional<sensor_kind> sensor_kind_of(const std::string_view name) noexcept
        {
            for (const sensor_kind kind : { sensor_kind::camera, sensor_kind::lidar, sensor_kind::gnss_imu })
            {
                if (name == to_string(kind))
                {
                    return kind;
                }
            }
            return std::nullopt;
        }

        geometry_chunk chunk_of(protocol::geometry_chunk& streamed)
        {
            geometry_chunk chunk;
            chunk.id = streamed.chunk;
            switch (streamed.topology)
            {
            case protocol::geometry_topology::triangles:
                chunk.topology = geometry_topology::triangles;
                break;
            case protocol::geometry_topology::lines:
                chunk.topology = geometry_topology::lines;
                break;
            case protocol::geometry_topology::line_strip:
                chunk.topology = geometry_topology::line_strip;
                break;
            case protocol::geometry_topology::points:
                chunk.topology = geometry_topology::points;
                break;
            }
            chunk.origin = streamed.origin;
            chunk.positions = std::move(streamed.positions);
            if (streamed.indices)
            {
                chunk.indices = std::move(*streamed.indices);
            }
            if (streamed.normals)
            {
                chunk.normals = std::move(*streamed.normals);
            }
            if (streamed.colors)
            {
                chunk.colors.reserve(streamed.colors->size());
                for (const protocol::color color : *streamed.colors)
                {
                    chunk.colors.push_back(std::bit_cast<std::array<std::uint8_t, 4>>(color));
                }
            }
            chunk.style = { .style_color = color_of(streamed.style.color),
                            .opacity = streamed.style.opacity,
                            .lit = streamed.style.lit,
                            .line_width = streamed.style.line_width,
                            .point_size = streamed.style.point_size,
                            .layer = streamed.style.draw_layer == protocol::draw_layer::overlay ?
                                         scene::draw_layer::overlay :
                                         scene::draw_layer::world };
            if (streamed.labels)
            {
                for (protocol::geometry_label& label : *streamed.labels)
                {
                    chunk.labels.push_back({ .position = label.position, .text = std::move(label.text) });
                }
            }
            return chunk;
        }

        // Stamps one kind of change; an entity without a stamp isn't a streamed one
        void stamp(
            scene::scene& scene,
            const entity target,
            std::optional<update_time> update_stamp::* kind,
            const update_time now)
        {
            if (scene.registry().all_of<update_stamp>(target))
            {
                scene.registry().patch<update_stamp>(target, [&](update_stamp& stamps) { stamps.*kind = now; });
            }
        }
    } // namespace

    void destroy_streamed_entities(scene::scene& scene)
    {
        entt::registry& registry = scene.registry();

        // Destroying a parent destroys its subtree, so later entries may already be gone
        const auto streamed = registry.view<streamed_entity>();
        std::vector<entity> doomed(streamed.begin(), streamed.end());
        for (const entity target : doomed)
        {
            if (scene.alive(target))
            {
                static_cast<void>(scene.destroy_entity(target));
            }
        }

        doomed.clear();
        for (const auto [helper, owner] : registry.view<represents>().each())
        {
            if (!scene.alive(owner.owner))
            {
                doomed.push_back(helper);
            }
        }
        for (const entity target : doomed)
        {
            if (scene.alive(target))
            {
                static_cast<void>(scene.destroy_entity(target));
            }
        }
    }

    void scene_applier::begin_run(scene::scene& scene, run_description run)
    {
        destroy_tiles(scene);
        destroy_streamed_entities(scene);
        index_.clear();
        gone_.clear();
        run_ = std::move(run);
    }

    void scene_applier::clear_host(scene::scene& scene, const std::size_t host)
    {
        const std::uint8_t host_index = run_.hosts.at(host).index;
        for (const protocol::entity_id id : index_.of(protocol::entity_source::host, host_index))
        {
            if (const auto found = index_.find(scene, id)) // unless it went with another
            {
                destroy(scene, *found);
            }
            index_.erase(id);
        }
        // The host starts over, and so do its ids
        std::erase_if(
            gone_,
            [&](const protocol::entity_id id)
            {
                return protocol::source_of(id) == protocol::entity_source::host &&
                       protocol::host_index_of(id) == host_index;
            });
    }

    applied_step scene_applier::apply(
        scene::scene& scene,
        std::vector<stream_message> messages,
        const avis::simulation::step_index step,
        const avis::simulation::simulation_duration time)
    {
        applied_step applied;
        for (stream_message& message : messages)
        {
            if (message.source > run_.hosts.size())
            {
                applied.problems.push_back(
                    network::make_error(
                        network::protocol_error_kind::invalid_value, "a message of no host of the run"));
                continue;
            }
            context current{ .scene = scene,
                             .applied = applied,
                             .now = { .step = step, .time = time },
                             .source = message.source,
                             .sequence = message.sequence };
            std::visit(
                [&]<typename Message>(Message& value)
                {
                    if constexpr (std::is_same_v<Message, protocol::world_host::ideal_objects_record>)
                    {
                        applied.objects.push_back({ .host = message.objects_of, .record = std::move(value) });
                    }
                    else
                    {
                        apply_message(current, value);
                    }
                },
                message.message);
        }
        for (const error& found : applied.problems)
        {
            log::get(logger_name)->warn("scene stream: step {}: {}", step, found.message);
        }
        return applied;
    }

    void scene_applier::apply_message(context& step, protocol::entity_update& message)
    {
        for (protocol::entity_operation& operation : message.operations)
        {
            if (operation.kind == protocol::entity_operation_kind::create)
            {
                create(step, operation);
            }
            else
            {
                remove(step, operation.entity);
            }
        }
    }

    void scene_applier::create(context& step, protocol::entity_operation& operation)
    {
        if (!owns(step.source, operation.entity))
        {
            problem(step, std::format("creates entity {:#x}, which isn't one of its ids", operation.entity));
            return;
        }
        if (index_.find(step.scene, operation.entity))
        {
            problem(step, std::format("creates entity {:#x}, which exists", operation.entity));
            return;
        }
        entity parent = entt::null;
        if (operation.parent != protocol::no_entity)
        {
            if (!owns(step.source, operation.parent) && !is_vehicle_of(step.source, operation.parent))
            {
                problem(
                    step,
                    std::format(
                        "creates entity {:#x} under {:#x}, which is another source's",
                        operation.entity,
                        operation.parent));
                return;
            }
            const auto found = target(step, operation.parent, "creates an entity under");
            if (!found)
            {
                gone_.insert(operation.entity); // it would have gone with its parent
                return;
            }
            parent = *found;
        }

        const scene::entity_category category = category_of(operation.category);
        const result<entity> created = step.scene.create_entity(
            { .id = operation.entity,
              .name = operation.name,
              .category = category,
              .parent = parent,
              .local = transform_of(operation.local_pose) });
        if (!created)
        {
            problem(step, std::format("creates entity {:#x}: {}", operation.entity, created.error().message));
            return;
        }
        index_.insert(operation.entity, *created);
        gone_.erase(operation.entity);

        entt::registry& registry = step.scene.registry();
        const auto flags = flags_of(operation.flags);
        if (!operation.layer.empty())
        {
            const committed_layer named{ .source = step.source, .layer = operation.layer };
            if (std::ranges::find(step.applied.layers, named) == step.applied.layers.end())
            {
                step.applied.layers.push_back(named);
            }
        }
        registry.emplace<streamed_entity>(
            *created, streamed_entity{ .category = category, .flags = flags, .layer = std::move(operation.layer) });
        registry.emplace<update_stamp>(*created, step.now, step.now, step.now, step.now);
        if (category == scene::entity_category::vehicle)
        {
            registry.emplace<vehicle>(
                *created, vehicle{ .primary = static_cast<bool>(flags & scene::streamed_entity_flags::primary) });
        }
        else if (category == scene::entity_category::sensor)
        {
            registry.emplace<sensor>(*created); // its kind comes with sensor.kind, in the same step
        }

        const protocol::display_description& display = operation.display;
        if (display.shape != protocol::display_shape::none)
        {
            display_shape shape{ .shape = shape_of(display.shape),
                                 .extent = display.extent,
                                 .shape_color = color_of(display.color),
                                 .opacity = display.opacity,
                                 .horizontal_fov = display.horizontal_fov,
                                 .vertical_fov = display.vertical_fov,
                                 .range = display.range };
            if (display.shape == protocol::display_shape::mesh_asset)
            {
                shape.mesh_hash = display.mesh_hash;
                if (const auto file = run_.mesh_files.find(display.mesh_hash); file != run_.mesh_files.end())
                {
                    shape.mesh_file = file->second;
                }
                else
                {
                    log::get(logger_name)
                        ->warn(
                            "scene stream: no host setup has the mesh {:016x} of '{}'",
                            display.mesh_hash,
                            operation.name);
                }
            }
            registry.emplace<display_shape>(*created, std::move(shape));
        }
    }

    void scene_applier::remove(context& step, const protocol::entity_id id)
    {
        if (!owns(step.source, id))
        {
            problem(step, std::format("deletes entity {:#x}, which isn't its own", id));
            return;
        }
        if (const auto found = target(step, id, "deletes"))
        {
            destroy(step.scene, *found);
        }
    }

    void scene_applier::apply_message(context& step, protocol::transform_update& message)
    {
        std::ranges::sort(message.discontinuous);
        for (const protocol::transform_entry& entry : message.transforms)
        {
            if (!owns(step.source, entry.entity))
            {
                problem(step, std::format("moves entity {:#x}, which isn't its own", entry.entity));
                continue;
            }
            const auto moved = target(step, entry.entity, "moves");
            if (!moved)
            {
                continue;
            }
            step.scene.set_local(
                *moved,
                transform_of(entry.local_pose),
                std::ranges::binary_search(message.discontinuous, entry.entity));
            if (entry.extent && step.scene.registry().all_of<display_shape>(*moved))
            {
                step.scene.registry().patch<display_shape>(
                    *moved, [&](display_shape& shape) { shape.extent = *entry.extent; });
            }
            stamp(step.scene, *moved, &update_stamp::pose, step.now);
        }
    }

    void scene_applier::apply_message(context& step, protocol::vehicle_state_update& message)
    {
        const auto moved = target(step, message.entity, "gives the state of");
        if (!moved)
        {
            return;
        }
        if (!step.scene.registry().all_of<vehicle>(*moved))
        {
            problem(step, std::format("gives the state of entity {:#x}, which isn't a vehicle", message.entity));
            return;
        }
        // A vehicle is a root (02 §6.2, checked in entity_update), so its pose is local
        const protocol::vehicle_state& state = message.state;
        step.scene.set_local(*moved, transform_of(state.pose), state.discontinuity);
        step.scene.registry().patch<vehicle>(
            *moved,
            [&](vehicle& component)
            {
                component.state = { .time = avis::simulation::simulation_duration{ state.simulation_time_ns },
                                    .linear_velocity = state.linear_velocity.cast<float>(),
                                    .angular_velocity = state.angular_velocity.cast<float>(),
                                    .acceleration = state.acceleration.cast<float>(),
                                    .speed = static_cast<float>(state.speed),
                                    .steering_angle = state.steering_angle };
            });
        stamp(step.scene, *moved, &update_stamp::pose, step.now);
    }

    void scene_applier::apply_message(context& step, protocol::entity_properties& message)
    {
        entt::registry& registry = step.scene.registry();
        for (protocol::property_update& update : message.updates)
        {
            // A host sets its vehicle's too
            if (!owns(step.source, update.entity) && !is_vehicle_of(step.source, update.entity))
            {
                problem(step, std::format("sets properties of entity {:#x}, which isn't its own", update.entity));
                continue;
            }
            const auto changed = target(step, update.entity, "sets properties of");
            if (!changed)
            {
                continue;
            }
            static_cast<void>(registry.get_or_emplace<properties>(*changed));
            registry.patch<properties>(
                *changed,
                [&](properties& values)
                {
                    for (const protocol::property_entry& entry : update.set)
                    {
                        values.set(entry.key, entry.value.value, entry.unit);
                    }
                    for (const std::string& key : update.removed)
                    {
                        values.remove(key);
                    }
                });
            stamp(step.scene, *changed, &update_stamp::properties, step.now);

            for (protocol::property_entry& entry : update.set)
            {
                if (entry.key == "sensor.kind" && registry.all_of<sensor>(*changed))
                {
                    const auto* const name = std::get_if<std::string>(&entry.value.value);
                    if (const auto kind = name != nullptr ? sensor_kind_of(*name) : std::nullopt)
                    {
                        registry.patch<sensor>(*changed, [&](sensor& component) { component.kind = *kind; });
                    }
                }
                std::optional<double> value;
                if (const auto* const integer = std::get_if<std::int64_t>(&entry.value.value))
                {
                    value = static_cast<double>(*integer);
                }
                else if (const auto* const number = std::get_if<double>(&entry.value.value))
                {
                    value = *number;
                }
                if (value)
                {
                    step.applied.signals.push_back(
                        { .source = step.source,
                          .entity = update.entity,
                          .key = std::move(entry.key),
                          .value = *value,
                          .unit = std::move(entry.unit) });
                }
            }
        }
    }

    void scene_applier::apply_message(context& step, protocol::geometry_update& message)
    {
        if (!owns(step.source, message.entity))
        {
            problem(step, std::format("draws entity {:#x}, which isn't its own", message.entity));
            return;
        }
        const auto drawn = target(step, message.entity, "draws");
        if (!drawn)
        {
            return;
        }
        entt::registry& registry = step.scene.registry();
        static_cast<void>(registry.get_or_emplace<belief_geometry>(*drawn));
        registry.patch<belief_geometry>(
            *drawn,
            [&](belief_geometry& geometry)
            {
                if (message.clear)
                {
                    geometry.clear();
                }
                for (protocol::geometry_chunk& chunk : message.chunks)
                {
                    if (chunk.operation == protocol::chunk_operation::remove)
                    {
                        geometry.remove(chunk.chunk);
                    }
                    else
                    {
                        geometry.replace(chunk_of(chunk));
                    }
                }
            });
        stamp(step.scene, *drawn, &update_stamp::geometry, step.now);
    }

    void scene_applier::apply_message(context& step, protocol::world_tiles& message)
    {
        destroy_tiles(step.scene);
        step.applied.sun = message.sun;
        if (message.tiles.empty())
        {
            return;
        }
        const result<entity> group =
            step.scene.create_entity({ .name = world_group_name, .category = scene::entity_category::group });
        if (!group)
        {
            problem(step, std::format("the world's tiles: {}", group.error().message));
            return;
        }
        tiles_ = *group;

        std::unordered_map<std::uint64_t, Eigen::Isometry3d> anchors;
        for (const protocol::tile_anchor& anchor : message.anchors)
        {
            Eigen::Isometry3d to_run = Eigen::Isometry3d::Identity();
            to_run.linear() = anchor.rotation.normalized().toRotationMatrix();
            to_run.translation() = anchor.translation;
            anchors.insert_or_assign(anchor.anchor_cell, to_run);
        }
        entt::registry& registry = step.scene.registry();
        for (const protocol::tile_entry& tile : message.tiles)
        {
            const auto anchor = anchors.find(tile.anchor_cell);
            if (anchor == anchors.end())
            {
                problem(step, std::format("tile {:#x} has no anchor {:#x}", tile.tile_id, tile.anchor_cell));
                continue;
            }
            // Placed in double: an anchor can be kilometres from the run's origin
            const Eigen::Vector3d position = anchor->second * tile.origin;
            const Eigen::Quaterniond rotation{ anchor->second.linear() };
            const result<entity> created = step.scene.create_entity(
                { .name = std::format("tile {:x}", tile.tile_id),
                  .category = scene::entity_category::world_tile,
                  .parent = *tiles_,
                  .local = { .position = position.cast<float>(), .rotation = rotation.cast<float>() } });
            if (!created)
            {
                problem(step, std::format("tile {:#x}: {}", tile.tile_id, created.error().message));
                continue;
            }
            world_tile component{ .tile_id = tile.tile_id, .anchor_cell = tile.anchor_cell };
            for (const protocol::tile_lod& lod : tile.lods)
            {
                component.lods.push_back({ .lod = lod.lod, .hash = lod.hash });
            }
            component.bounds = { .minimum = (tile.bounds_min.cast<double>() - tile.origin).cast<float>(),
                                 .maximum = (tile.bounds_max.cast<double>() - tile.origin).cast<float>() };
            registry.emplace<world_tile>(*created, std::move(component));
        }
    }

    void scene_applier::apply_message(context& step, protocol::timeline_event& message)
    {
        for (protocol::timeline_event_entry& entry : message.events)
        {
            step.applied.events.push_back({ .source = step.source, .event = std::move(entry) });
        }
    }

    std::optional<entity> scene_applier::target(context& step, const protocol::entity_id id, const char* const what)
    {
        const auto found = index_.find(step.scene, id);
        if (!found && !gone_.contains(id) && !index_.contains(id))
        {
            problem(step, std::format("{} entity {:#x}, which doesn't exist", what, id));
        }
        return found;
    }

    bool scene_applier::owns(const std::size_t source, const protocol::entity_id id) const noexcept
    {
        if (protocol::local_of(id) == 0)
        {
            return false;
        }
        return source == 0 ?
                   protocol::source_of(id) == protocol::entity_source::world && protocol::host_index_of(id) == 0 :
                   protocol::source_of(id) == protocol::entity_source::host &&
                       protocol::host_index_of(id) == run_.hosts[source - 1].index;
    }

    bool scene_applier::is_vehicle_of(const std::size_t source, const protocol::entity_id id) const noexcept
    {
        return source != 0 && id != protocol::no_entity && run_.hosts[source - 1].vehicle == id;
    }

    void scene_applier::destroy(scene::scene& scene, const entity doomed)
    {
        for (const scene::destroyed_entity& destroyed : scene.destroy_entity(doomed))
        {
            if (index_.erase(destroyed.id))
            {
                gone_.insert(destroyed.id);
            }
        }
    }

    void scene_applier::destroy_tiles(scene::scene& scene)
    {
        if (tiles_ && scene.alive(*tiles_))
        {
            static_cast<void>(scene.destroy_entity(*tiles_));
        }
        tiles_.reset();
    }

    void scene_applier::problem(context& step, std::string message)
    {
        step.applied.problems.push_back(
            network::make_error(
                network::protocol_error_kind::invalid_value,
                std::format(
                    "{}, message {}: {}",
                    step.source == 0 ? "world" : run_.hosts[step.source - 1].id,
                    step.sequence,
                    message)));
    }
} // namespace avis::workbench::simulation
