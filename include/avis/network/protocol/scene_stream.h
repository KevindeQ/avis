#ifndef AVIS_NETWORK_PROTOCOL_SCENE_STREAM_H
#define AVIS_NETWORK_PROTOCOL_SCENE_STREAM_H

// The scene stream (docs/design/02-communication.md §6; docs/tasks/13-network.md §13.10): published by the World and by
// each host, pub/sub, reliable. Every message starts with step_index and carries its source's stream sequence in its
// frame header. Within a step a source publishes in a fixed order (scene_stream_order below).

#include "avis/error.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avis::network::protocol
{
    // ---- entity_update (02 §6.2)

    enum class entity_operation_kind : std::uint8_t
    {
        create,
        remove // the entity and its subtree
    };

    constexpr enum_range<entity_operation_kind> enum_values(entity_operation_kind) noexcept
    {
        return { entity_operation_kind::create, entity_operation_kind::remove };
    }

    // For the scene tree's icons and filters, never for logic
    enum class entity_category : std::uint8_t
    {
        group,
        vehicle,
        actor,
        sensor,
        object,
        geometry,
        route
    };

    constexpr enum_range<entity_category> enum_values(entity_category) noexcept
    {
        return { entity_category::group, entity_category::route };
    }

    enum class entity_flags : std::uint16_t
    {
        none = 0,
        primary = 1 << 0, // a hosted vehicle, a candidate for the follow camera
        pickable = 1 << 1,
        hidden_by_default = 1 << 2
    };

    constexpr enum_flags<entity_flags> enum_values(entity_flags) noexcept
    {
        return { 0b111 };
    }

    constexpr entity_flags operator|(const entity_flags a, const entity_flags b) noexcept
    {
        return static_cast<entity_flags>(static_cast<std::uint16_t>(a) | static_cast<std::uint16_t>(b));
    }

    constexpr entity_flags operator&(const entity_flags a, const entity_flags b) noexcept
    {
        return static_cast<entity_flags>(static_cast<std::uint16_t>(a) & static_cast<std::uint16_t>(b));
    }

    constexpr bool has_flag(const entity_flags flags, const entity_flags flag) noexcept
    {
        return (flags & flag) == flag && flag != entity_flags::none;
    }

    enum class display_shape : std::uint8_t
    {
        none,
        box,
        vehicle,
        mesh_asset,
        axes,
        frustum
    };

    constexpr enum_range<display_shape> enum_values(display_shape) noexcept
    {
        return { display_shape::none, display_shape::frustum };
    }

    // How the Workbench draws an entity. Every field is on the wire whatever the shape.
    struct display_description
    {
        display_shape shape = display_shape::none;
        Eigen::Vector3f extent = Eigen::Vector3f::Zero();
        protocol::color color;
        float opacity = 1.0f;
        float horizontal_fov = 0.0f; // frustum: rad
        float vertical_fov = 0.0f; // frustum: rad
        float range = 0.0f; // frustum: m
        std::uint64_t mesh_hash = 0; // mesh_asset: a vehicle's display model or contact mesh

        template<typename View>
        void serialize(View& view)
        {
            view.field(shape);
            view.field(extent);
            view.field(color);
            view.field(opacity);
            view.field(horizontal_fov);
            view.field(vertical_fov);
            view.field(range);
            view.field(mesh_hash);
        }
    };

    // A create carries every field; a remove only kind and entity
    struct entity_operation
    {
        entity_operation_kind kind = entity_operation_kind::create;
        entity_id entity = no_entity;
        entity_id parent = no_entity; // no_entity = world root
        std::string name;
        entity_category category = entity_category::group;
        entity_flags flags = entity_flags::none;
        std::string layer; // the debug layer, such as planner/candidates; empty for none
        display_description display;
        pose local_pose; // relative to the parent

        template<typename View>
        void serialize(View& view)
        {
            view.field(kind);
            view.field(entity);
            if (kind != entity_operation_kind::create)
            {
                return;
            }
            view.field(parent);
            view.field(name);
            view.field(category);
            view.field(flags);
            view.field(layer);
            view.field(display);
            view.field(local_pose);
        }
    };

    struct entity_update
    {
        static constexpr message_type type = message_type::entity_update;

        std::uint64_t step_index = 0;
        std::vector<entity_operation> operations; // applied in order

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(operations);
        }
    };

    // ---- transform_update (02 §6.3)

    struct transform_entry
    {
        entity_id entity = no_entity;
        pose local_pose;
        std::optional<Eigen::Vector3f> extent; // when the size changed

        template<typename View>
        void serialize(View& view)
        {
            view.field(entity);
            view.field(local_pose);
            view.field(extent);
        }
    };

    struct transform_update
    {
        static constexpr message_type type = message_type::transform_update;

        std::uint64_t step_index = 0;
        std::vector<transform_entry> transforms; // only entities whose pose or size changed
        std::vector<entity_id> discontinuous; // jumps; each also in transforms

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(transforms);
            view.field(discontinuous);
        }
    };

    // ---- vehicle_state (02 §6.4): named vehicle_state_update, since vehicle_state is the shared struct

    struct vehicle_state_update
    {
        static constexpr message_type type = message_type::vehicle_state;

        std::uint64_t step_index = 0;
        entity_id entity = no_entity;
        vehicle_state state;

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(entity);
            view.field(state);
        }
    };

    // ---- entity_properties (02 §6.5)

    struct property_entry
    {
        std::string key; // dotted, such as control.steering
        property_value value;
        std::string unit;

        template<typename View>
        void serialize(View& view)
        {
            view.field(key);
            view.field(value);
            view.field(unit);
        }
    };

    struct property_update
    {
        entity_id entity = no_entity;
        std::vector<property_entry> set;
        std::vector<std::string> removed;

        template<typename View>
        void serialize(View& view)
        {
            view.field(entity);
            view.field(set);
            view.field(removed);
        }
    };

    struct entity_properties
    {
        static constexpr message_type type = message_type::entity_properties;

        std::uint64_t step_index = 0;
        std::vector<property_update> updates; // only changed properties

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(updates);
        }
    };

    // ---- geometry_update (02 §6.6)

    enum class chunk_operation : std::uint8_t
    {
        replace,
        remove
    };

    constexpr enum_range<chunk_operation> enum_values(chunk_operation) noexcept
    {
        return { chunk_operation::replace, chunk_operation::remove };
    }

    enum class geometry_topology : std::uint8_t
    {
        triangles,
        lines,
        line_strip,
        points
    };

    constexpr enum_range<geometry_topology> enum_values(geometry_topology) noexcept
    {
        return { geometry_topology::triangles, geometry_topology::points };
    }

    // Where a chunk is drawn; not the debug layer of entity_operation
    enum class draw_layer : std::uint8_t
    {
        world,
        overlay
    };

    constexpr enum_range<draw_layer> enum_values(draw_layer) noexcept
    {
        return { draw_layer::world, draw_layer::overlay };
    }

    struct geometry_style
    {
        protocol::color color;
        float opacity = 1.0f;
        bool lit = false;
        float line_width = 1.0f; // px
        float point_size = 0.1f; // m
        protocol::draw_layer draw_layer = draw_layer::world;

        template<typename View>
        void serialize(View& view)
        {
            view.field(color);
            view.field(opacity);
            view.field(lit);
            view.field(line_width);
            view.field(point_size);
            view.field(draw_layer);
        }
    };

    struct geometry_label
    {
        Eigen::Vector3f position = Eigen::Vector3f::Zero(); // in the chunk's frame
        std::string text;

        template<typename View>
        void serialize(View& view)
        {
            view.field(position);
            view.field(text);
        }
    };

    struct geometry_chunk
    {
        std::uint32_t chunk = 0; // the chunk's id within the entity
        chunk_operation operation = chunk_operation::replace;
        geometry_topology topology = geometry_topology::triangles;
        Eigen::Vector3d origin = Eigen::Vector3d::Zero(); // relative to the entity
        std::vector<Eigen::Vector3f> positions; // relative to origin
        std::optional<std::vector<std::uint32_t>> indices; // triangles and lines
        std::optional<std::vector<Eigen::Vector3f>> normals;
        std::optional<std::vector<protocol::color>> colors; // per vertex
        geometry_style style;
        std::optional<std::vector<geometry_label>> labels;

        template<typename View>
        void serialize(View& view)
        {
            view.field(chunk);
            view.field(operation);
            view.field(topology);
            view.field(origin);
            view.field(positions);
            view.field(indices);
            view.field(normals);
            view.field(colors);
            view.field(style);
            view.field(labels);
        }
    };

    struct geometry_update
    {
        static constexpr message_type type = message_type::geometry_update;

        std::uint64_t step_index = 0;
        entity_id entity = no_entity; // a geometry or route entity
        std::vector<geometry_chunk> chunks; // changed chunks only
        bool clear = false; // drop every chunk of the entity before applying chunks

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(entity);
            view.field(chunks);
            view.field(clear);
        }
    };

    // ---- world_tiles (02 §6.7)

    // One rigid transform per anchor cell of the world
    struct tile_anchor
    {
        std::uint64_t anchor_cell = 0;
        Eigen::Vector3d translation = Eigen::Vector3d::Zero(); // anchor_to_run
        Eigen::Quaterniond rotation = Eigen::Quaterniond::Identity(); // anchor_to_run, w, x, y, z

        template<typename View>
        void serialize(View& view)
        {
            view.field(anchor_cell);
            view.field(translation);
            view.field(rotation);
        }
    };

    struct tile_lod
    {
        std::uint8_t lod = 0;
        std::uint64_t hash = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(lod);
            view.field(hash);
        }
    };

    struct tile_entry
    {
        std::uint64_t tile_id = 0;
        std::uint64_t anchor_cell = 0;
        std::vector<tile_lod> lods;
        Eigen::Vector3d origin = Eigen::Vector3d::Zero(); // anchor frame
        Eigen::Vector3f bounds_min = Eigen::Vector3f::Zero(); // anchor frame
        Eigen::Vector3f bounds_max = Eigen::Vector3f::Zero();

        template<typename View>
        void serialize(View& view)
        {
            view.field(tile_id);
            view.field(anchor_cell);
            view.field(lods);
            view.field(origin);
            view.field(bounds_min);
            view.field(bounds_max);
        }
    };

    // The run's sun (04a §8)
    struct sun
    {
        Eigen::Vector3f direction = Eigen::Vector3f::UnitZ(); // towards the sun, run frame, unit length
        Eigen::Vector3f color = Eigen::Vector3f::Ones(); // linear RGB

        template<typename View>
        void serialize(View& view)
        {
            view.field(direction);
            view.field(color);
        }
    };

    struct world_tiles
    {
        static constexpr message_type type = message_type::world_tiles;

        std::uint64_t step_index = 0;
        std::vector<tile_anchor> anchors;
        std::vector<tile_entry> tiles;
        protocol::sun sun;

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(anchors);
            view.field(tiles);
            view.field(sun);
        }
    };

    // ---- timeline_event (02 §6.8)

    enum class timeline_event_kind : std::uint8_t
    {
        contact_start,
        contact_end,
        left_drivable,
        entered_drivable,
        no_ground,
        host_fault,
        warning,
        sensor_degraded,
        sensor_no_data,
        privileged_use,
        model_event
    };

    constexpr enum_range<timeline_event_kind> enum_values(timeline_event_kind) noexcept
    {
        return { timeline_event_kind::contact_start, timeline_event_kind::model_event };
    }

    struct timeline_event_entry
    {
        timeline_event_kind kind = timeline_event_kind::warning;
        std::string host_id; // the host it concerns, or empty
        entity_id entity = no_entity; // contacts: the vehicle
        entity_id other = no_entity; // contacts: what it touched
        std::string name; // model_event: the event's name; contacts: the contact type; privileged_use: the request
        std::string message; // shown when the marker is clicked

        template<typename View>
        void serialize(View& view)
        {
            view.field(kind);
            view.field(host_id);
            view.field(entity);
            view.field(other);
            view.field(name);
            view.field(message);
        }
    };

    struct timeline_event
    {
        static constexpr message_type type = message_type::timeline_event;

        std::uint64_t step_index = 0;
        std::vector<timeline_event_entry> events;

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(events);
        }
    };

    // ---- The stream's order within a step (02 §6). A source may publish several messages of one type in a step
    // (geometry_update per entity), but never an earlier type after a later one.

    inline constexpr std::array scene_stream_order{
        message_type::entity_update,  message_type::world_tiles,       message_type::transform_update,
        message_type::vehicle_state,  message_type::entity_properties, message_type::geometry_update,
        message_type::timeline_event,
    };

    // The type's position in scene_stream_order, or -1 for a type outside the scene stream
    constexpr int scene_stream_rank(const message_type type) noexcept
    {
        for (std::size_t index = 0; index < scene_stream_order.size(); ++index)
        {
            if (scene_stream_order[index] == type)
            {
                return static_cast<int>(index);
            }
        }
        return -1;
    }

    // Whether next may follow previous within one step of one source; false when either isn't a scene stream type
    constexpr bool follows_scene_stream_order(const message_type previous, const message_type next) noexcept
    {
        const int previous_rank = scene_stream_rank(previous);
        const int next_rank = scene_stream_rank(next);
        return previous_rank >= 0 && next_rank >= 0 && next_rank >= previous_rank;
    }

    // ---- Checks with no scene types (02 §6.2, §6.3); a violation is protocol_error_kind::invalid_value

    // Every discontinuous id is in transforms
    result<void> validate(const transform_update& update);

    // Within the message: a created entity isn't no_entity or its own parent, parents are created before their
    // children, and vehicles are roots
    result<void> validate(const entity_update& update);
} // namespace avis::network::protocol

#endif
