#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_WORLD_SERVICES_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_WORLD_SERVICES_H

// The world services (docs/design/02a-world-host-protocol.md §6.1, §6.2; docs/tasks/13-network.md §13.12): world_info,
// ground and route. Always available, never privileged. Also the request prefix, statuses and tile handles the
// privileged requests share (privileged.h).

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace avis::network::protocol::world_host
{
    // ---- Shared by every request a host makes of the World (02a §6.1)

    // Who asks, at which step, and the host's count of its World requests in that step (from 0)
    struct request_prefix
    {
        std::string host_id;
        std::uint64_t step_index = 0;
        std::uint32_t request_index = 0;

        bool operator==(const request_prefix&) const = default;

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(step_index);
            view.field(request_index);
        }
    };

    // The status of a world service's or privileged request's reply
    enum class request_status : std::uint8_t
    {
        ok,
        refused, // a privileged request the host setup switched off, or a capture from a host
        not_found, // an unknown route, model or tile
        invalid_request, // the diagnostics say which field
        failed
    };

    constexpr enum_range<request_status> enum_values(request_status) noexcept
    {
        return { request_status::ok, request_status::failed };
    }

    // A tile payload the host may fetch (02a §7.1), origin and bounds in the anchor frame
    struct tile_handle
    {
        std::uint64_t tile_id = 0;
        std::uint64_t anchor_cell = 0;
        std::uint64_t hash = 0; // the stored tile's xxh3
        Eigen::Vector3d origin = Eigen::Vector3d::Zero();
        Eigen::Vector3d bounds_min = Eigen::Vector3d::Zero();
        Eigen::Vector3d bounds_max = Eigen::Vector3d::Zero();
        std::string key; // keys::world_tile with the request's LOD and filter

        template<typename View>
        void serialize(View& view)
        {
            view.field(tile_id);
            view.field(anchor_cell);
            view.field(hash);
            view.field(origin);
            view.field(bounds_min);
            view.field(bounds_max);
            view.field(key);
        }
    };

    // A polyline with a width, around which a request takes tiles
    struct corridor
    {
        std::vector<Eigen::Vector3d> polyline; // run frame
        float width = 0.0f; // m, in total

        template<typename View>
        void serialize(View& view)
        {
            view.field(polyline);
            view.field(width);
        }
    };

    // ---- world_info (02a §6.2)

    struct world_info_request
    {
        static constexpr message_type type = message_type::world_info_request;

        request_prefix prefix;

        template<typename View>
        void serialize(View& view)
        {
            view.field(prefix);
        }
    };

    // An entry of the world's class table (04a)
    struct world_class
    {
        std::uint8_t id = 0;
        std::string name;
        bool ground = false;
        bool drivable = false;
        float slope_limit = 0.0f; // rad

        template<typename View>
        void serialize(View& view)
        {
            view.field(id);
            view.field(name);
            view.field(ground);
            view.field(drivable);
            view.field(slope_limit);
        }
    };

    // An entry of the material table: a class's default surface
    struct world_material
    {
        std::uint8_t class_id = 0;
        float friction = 0.0f;
        float rolling_resistance = 0.0f; // a hint

        template<typename View>
        void serialize(View& view)
        {
            view.field(class_id);
            view.field(friction);
            view.field(rolling_resistance);
        }
    };

    // A tile's absolute accuracy (04a), in m, 1σ
    struct tile_accuracy
    {
        std::uint64_t tile_id = 0;
        float horizontal = 0.0f;
        float vertical = 0.0f;

        template<typename View>
        void serialize(View& view)
        {
            view.field(tile_id);
            view.field(horizontal);
            view.field(vertical);
        }
    };

    struct world_info_reply
    {
        static constexpr message_type type = message_type::world_info_reply;

        request_status status = request_status::ok;
        std::vector<diagnostic> diagnostics;
        std::string name;
        std::string provenance; // where the world comes from: dataset, drive, processing
        protocol::run_frame run_frame; // its datum is the world's
        std::uint8_t anchor_level = 16; // the quadtree levels (04a §3)
        std::uint8_t tile_level = 20;
        std::uint8_t coarsest_lod_level = 17;
        std::vector<std::uint64_t> extent; // the world's tile ids
        std::vector<world_class> classes;
        float h_up = 2.0f; // the ground rule's ray start above the point, m (D-222)
        float h_down = 5.0f; // its reach below the point, m
        std::vector<world_material> materials;
        std::vector<tile_accuracy> accuracies;

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(diagnostics);
            view.field(name);
            view.field(provenance);
            view.field(run_frame);
            view.field(anchor_level);
            view.field(tile_level);
            view.field(coarsest_lod_level);
            view.field(extent);
            view.field(classes);
            view.field(h_up);
            view.field(h_down);
            view.field(materials);
            view.field(accuracies);
        }
    };

    // ---- ground (02a §6.2): points, or a corridor's ground tiles

    // Run-frame points, typically every wheel in one request per step (D-226)
    struct ground_points
    {
        std::vector<Eigen::Vector3d> points;

        template<typename View>
        void serialize(View& view)
        {
            view.field(points);
        }
    };

    // The ground tiles around a corridor, as world_geometry with the ground filter; not privileged
    struct ground_corridor
    {
        world_host::corridor corridor;
        std::uint8_t lod = 0;
        std::vector<std::string> known_keys; // tile keys the host already has

        template<typename View>
        void serialize(View& view)
        {
            view.field(corridor);
            view.field(lod);
            view.field(known_keys);
        }
    };

    // The alternative's index (u8) on the wire, then the alternative
    using ground_query = std::variant<ground_points, ground_corridor>;

    struct ground_request
    {
        static constexpr message_type type = message_type::ground_request;

        request_prefix prefix;
        ground_query query;

        template<typename View>
        void serialize(View& view)
        {
            view.field(prefix);
            field_variant(view, query);
        }
    };

    // The answer for one point: the first ground face a ray from h_up above it hits, within h_down below it
    struct ground_sample
    {
        bool no_ground = false; // nothing hit; the other fields are 0
        double height = 0.0; // run frame z
        Eigen::Vector3f normal = Eigen::Vector3f::UnitZ();
        std::uint8_t class_id = 0;
        std::uint8_t material = 0;
        bool drivable = false;

        template<typename View>
        void serialize(View& view)
        {
            view.field(no_ground);
            view.field(height);
            view.field(normal);
            view.field(class_id);
            view.field(material);
            view.field(drivable);
        }
    };

    // Points: samples in request order, no tiles. Corridor: tiles and their anchors, no samples.
    struct ground_reply
    {
        static constexpr message_type type = message_type::ground_reply;

        request_status status = request_status::ok;
        std::vector<diagnostic> diagnostics;
        std::vector<ground_sample> samples;
        std::vector<tile_handle> tiles;
        std::vector<tile_anchor> anchors; // one per anchor cell of tiles

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(diagnostics);
            view.field(samples);
            view.field(tiles);
            view.field(anchors);
        }
    };

    // ---- route (02a §6.2)

    struct route_request
    {
        static constexpr message_type type = message_type::route_request;

        request_prefix prefix;
        std::optional<std::string> name; // absent: the route the scenario assigned
        bool timed = false; // also the recorded poses (recorded_drive)

        template<typename View>
        void serialize(View& view)
        {
            view.field(prefix);
            view.field(name);
            view.field(timed);
        }
    };

    struct timed_pose
    {
        std::int64_t time_ns = 0; // 0 at the window start (04 §2.3)
        protocol::pose pose;

        template<typename View>
        void serialize(View& view)
        {
            view.field(time_ns);
            view.field(pose);
        }
    };

    // Bulk-reply class: a timed route is large (A-90)
    struct route_reply
    {
        static constexpr message_type type = message_type::route_reply;

        request_status status = request_status::ok;
        std::vector<diagnostic> diagnostics;
        std::string name;
        std::vector<Eigen::Vector3d> points; // run frame
        std::vector<float> speed_hints; // m/s per point, or empty
        double length = 0.0; // m
        std::optional<std::vector<timed_pose>> poses; // when timed and the route has recorded timing

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(diagnostics);
            view.field(name);
            view.field(points);
            view.field(speed_hints);
            view.field(length);
            view.field(poses);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
