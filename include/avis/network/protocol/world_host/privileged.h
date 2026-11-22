#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_PRIVILEGED_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_PRIVILEGED_H

// The privileged requests (docs/design/02a-world-host-protocol.md §6.1, §6.3, §7; docs/tasks/13-network.md §13.12):
// world_geometry with its tile payloads, and ideal_objects. A request the host setup switched off is answered with
// request_status::refused and a diagnostic.

#include "avis/network/key_expressions.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace avis::network::protocol::world_host
{
    // ---- world_geometry (02a §7.1)

    struct circle
    {
        Eigen::Vector3d centre = Eigen::Vector3d::Zero(); // run frame
        float radius = 0.0f; // m

        template<typename View>
        void serialize(View& view)
        {
            view.field(centre);
            view.field(radius);
        }
    };

    // The alternative's index (u8) on the wire, then the alternative
    using region = std::variant<circle, corridor>;

    struct world_geometry_request
    {
        static constexpr message_type type = message_type::world_geometry_request;

        request_prefix prefix;
        world_host::region region;
        keys::tile_filter filter = keys::tile_filter::all;
        std::uint8_t lod = 0; // the tile level's, or a coarser one (04a §6.3)
        std::vector<std::string> known_keys; // tile keys the host already has

        template<typename View>
        void serialize(View& view)
        {
            view.field(prefix);
            field_variant(view, region);
            view.field(filter);
            view.field(lod);
            view.field(known_keys);
        }
    };

    struct world_geometry_reply
    {
        static constexpr message_type type = message_type::world_geometry_reply;

        request_status status = request_status::ok;
        std::vector<diagnostic> diagnostics;
        std::vector<tile_handle> tiles; // the region's tiles the host doesn't have yet
        std::vector<tile_anchor> anchors; // anchor_to_run per anchor cell of tiles

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(diagnostics);
            view.field(tiles);
            view.field(anchors);
        }
    };

    // ---- tile (02a §7.2): the reply to a tile key, bulk-reply class. z up in the tile's anchor frame, positions
    // relative to the tile origin; filtered by class and LOD. No textures (D-237).

    struct tile_payload
    {
        static constexpr message_type type = message_type::tile_payload;

        std::vector<Eigen::Vector3f> positions;
        std::vector<std::uint32_t> indices; // three per face
        std::vector<std::uint8_t> face_class; // one per face
        std::vector<std::uint8_t> face_material;
        std::vector<std::uint8_t> face_filled; // 1 for faces that fill a hole of the capture
        std::optional<std::vector<Eigen::Vector3f>> normals; // per vertex

        template<typename View>
        void serialize(View& view)
        {
            view.field(positions);
            view.field(indices);
            view.field(face_class);
            view.field(face_material);
            view.field(face_filled);
            view.field(normals);
        }
    };

    // ---- ideal_objects (02a §6.3): perfect perception on request, from the simulation truth

    enum class occlusion_mode : std::uint8_t
    {
        mesh, // rays from the origin must reach min_visible of the box's sample points; range at most R
        none
    };

    constexpr enum_range<occlusion_mode> enum_values(occlusion_mode) noexcept
    {
        return { occlusion_mode::mesh, occlusion_mode::none };
    }

    enum class object_frame : std::uint8_t
    {
        vehicle, // the requesting host's vehicle frame
        run
    };

    constexpr enum_range<object_frame> enum_values(object_frame) noexcept
    {
        return { object_frame::vehicle, object_frame::run };
    }

    // Seeded from the host's seed, the step index and the request index
    struct object_noise
    {
        float position_stddev = 0.0f; // m
        float yaw_stddev = 0.0f; // rad
        float dropout_probability = 0.0f;
        float size_bias_stddev = 0.0f; // m, constant per track

        template<typename View>
        void serialize(View& view)
        {
            view.field(position_stddev);
            view.field(yaw_stddev);
            view.field(dropout_probability);
            view.field(size_bias_stddev);
        }
    };

    struct ideal_objects_request
    {
        static constexpr message_type type = message_type::ideal_objects_request;

        request_prefix prefix;
        std::optional<pose> origin; // absent: the requesting host's vehicle
        std::optional<float> range; // m from the origin; absent: unlimited
        std::vector<std::uint8_t> classes; // ids of the class table; empty: every class
        occlusion_mode occlusion = occlusion_mode::mesh;
        float min_visible = 0.1f;
        object_frame frame = object_frame::vehicle;
        std::optional<object_noise> noise;

        template<typename View>
        void serialize(View& view)
        {
            view.field(prefix);
            view.field(origin);
            view.field(range);
            view.field(classes);
            view.field(occlusion);
            view.field(min_visible);
            view.field(frame);
            view.field(noise);
        }
    };

    enum class object_origin : std::uint8_t
    {
        recorded_actor,
        stationary_actor,
        hosted_vehicle
    };

    constexpr enum_range<object_origin> enum_values(object_origin) noexcept
    {
        return { object_origin::recorded_actor, object_origin::hosted_vehicle };
    }

    struct ideal_object
    {
        std::uint64_t track_id = 0;
        std::uint8_t class_id = 0;
        Eigen::Vector3d centre = Eigen::Vector3d::Zero(); // in the request's frame
        Eigen::Vector3f extent = Eigen::Vector3f::Zero(); // full size, m
        float yaw = 0.0f; // rad
        Eigen::Vector3f velocity = Eigen::Vector3f::Zero();
        Eigen::Vector3f acceleration = Eigen::Vector3f::Zero();
        float confidence = 1.0f; // 1 without noise
        object_origin origin_type = object_origin::recorded_actor;

        template<typename View>
        void serialize(View& view)
        {
            view.field(track_id);
            view.field(class_id);
            view.field(centre);
            view.field(extent);
            view.field(yaw);
            view.field(velocity);
            view.field(acceleration);
            view.field(confidence);
            view.field(origin_type);
        }
    };

    struct ideal_objects_reply
    {
        static constexpr message_type type = message_type::ideal_objects_reply;

        request_status status = request_status::ok;
        std::vector<diagnostic> diagnostics; // also when the effective range is below the one asked for (D-245)
        std::uint64_t step_index = 0;
        std::int64_t simulation_time_ns = 0;
        std::optional<float> effective_range; // absent: unlimited
        std::vector<ideal_object> objects;

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(diagnostics);
            view.field(step_index);
            view.field(simulation_time_ns);
            view.field(effective_range);
            view.field(objects);
        }
    };

    // Every request and its answer, published on keys::objects inside the step's range (02a §6.3)
    struct ideal_objects_record
    {
        static constexpr message_type type = message_type::ideal_objects_record;

        ideal_objects_request request;
        ideal_objects_reply reply;

        template<typename View>
        void serialize(View& view)
        {
            view.field(request);
            view.field(reply);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
