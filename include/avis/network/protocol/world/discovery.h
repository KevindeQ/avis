#ifndef AVIS_NETWORK_PROTOCOL_WORLD_DISCOVERY_H
#define AVIS_NETWORK_PROTOCOL_WORLD_DISCOVERY_H

// Workbench ↔ World discovery and binding (docs/design/02-communication.md §5.2, §5.4;
// docs/tasks/13-network.md §13.11): world_describe, connect, disconnect.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/connection.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>

#include <cstdint>
#include <string>
#include <vector>

namespace avis::network::protocol::world
{
    using describe_request = basic_describe_request<message_type::world_describe_request>;

    // What a world asset pack offers (04a §6.2)
    enum class world_capability : std::uint8_t
    {
        recorded_actors,
        stationary_actors,
        semantics,
        textures,
        reflectivity
    };

    constexpr enum_range<world_capability> enum_values(world_capability) noexcept
    {
        return { world_capability::recorded_actors, world_capability::reflectivity };
    }

    // Where a world lies: its level-16 cells and a WGS84 box
    struct world_extent
    {
        std::vector<std::uint64_t> cells;
        Eigen::Vector2d wgs84_min = Eigen::Vector2d::Zero(); // latitude, longitude in degrees
        Eigen::Vector2d wgs84_max = Eigen::Vector2d::Zero();

        template<typename View>
        void serialize(View& view)
        {
            view.field(cells);
            view.field(wgs84_min);
            view.field(wgs84_max);
        }
    };

    struct recorded_time
    {
        std::int64_t start_ns = 0;
        std::int64_t end_ns = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(start_ns);
            view.field(end_ns);
        }
    };

    // One world the World can serve: the successor of iteration 1's data catalogue
    struct world_entry
    {
        std::string world_id;
        std::string name;
        std::string manifest_hash; // as the world setup pins it (04 §2.3)
        world_extent extent;
        std::vector<world_capability> capabilities;
        std::vector<std::string> routes; // route names
        std::vector<std::string> spawns; // spawn names
        world::recorded_time recorded_time;
        std::string main_drive;

        template<typename View>
        void serialize(View& view)
        {
            view.field(world_id);
            view.field(name);
            view.field(manifest_hash);
            view.field(extent);
            view.field(capabilities);
            view.field(routes);
            view.field(spawns);
            view.field(recorded_time);
            view.field(main_drive);
        }
    };

    // The features a World's GPU needs (01 §6.3); a World without all of them refuses every load with gpu_unsupported
    enum class gpu_features : std::uint8_t
    {
        none = 0,
        shader_model_6_6 = 1 << 0,
        bindless_tier_3 = 1 << 1,
        enhanced_barriers = 1 << 2,
        raytracing_1_1 = 1 << 3
    };

    constexpr enum_flags<gpu_features> enum_values(gpu_features) noexcept
    {
        return { 0b1111 };
    }

    constexpr gpu_features operator|(const gpu_features a, const gpu_features b) noexcept
    {
        return static_cast<gpu_features>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
    }

    inline constexpr gpu_features required_gpu_features =
        gpu_features::shader_model_6_6 | gpu_features::bindless_tier_3 | gpu_features::enhanced_barriers |
        gpu_features::raytracing_1_1;

    struct gpu_info
    {
        std::string adapter_name;
        gpu_features features = gpu_features::none; // those present

        bool supported() const noexcept
        {
            return features == required_gpu_features;
        }

        template<typename View>
        void serialize(View& view)
        {
            view.field(adapter_name);
            view.field(features);
        }
    };

    // Nothing in it depends on a run; the run frame comes with load
    struct describe_reply
    {
        static constexpr message_type type = message_type::world_describe_reply;

        std::string world_id;
        std::string world_version;
        std::string host_name;
        std::uint16_t protocol_major = 0; // Workbench ↔ World
        std::uint16_t protocol_minor = 0;
        std::uint16_t world_host_api_major = 0; // World ↔ host (02a §8)
        std::uint16_t world_host_api_minor = 0;
        protocol::binding binding;
        std::vector<world_entry> worlds;
        protocol::datum datum; // on the WGS84 ellipsoid
        std::vector<world_host::sensor_model_info> sensor_models;
        std::vector<std::string> world_services;
        std::vector<std::string> privileged_requests;
        gpu_info gpu;
        debug_mode_info debug_mode;

        template<typename View>
        void serialize(View& view)
        {
            view.field(world_id);
            view.field(world_version);
            view.field(host_name);
            view.field(protocol_major);
            view.field(protocol_minor);
            view.field(world_host_api_major);
            view.field(world_host_api_minor);
            view.field(binding);
            view.field(worlds);
            view.field(datum);
            view.field(sensor_models);
            view.field(world_services);
            view.field(privileged_requests);
            view.field(gpu);
            view.field(debug_mode);
        }
    };

    using connect_request = basic_connect_request<message_type::world_connect_request>;
    using connect_reply = basic_connect_reply<message_type::world_connect_reply>;
    using disconnect_request = basic_empty_request<message_type::world_disconnect_request>;
    using disconnect_reply = basic_status_reply<message_type::world_disconnect_reply>;
} // namespace avis::network::protocol::world

#endif
