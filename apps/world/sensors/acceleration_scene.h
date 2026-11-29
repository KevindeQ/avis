#ifndef AVIS_WORLD_SENSORS_ACCELERATION_SCENE_H
#define AVIS_WORLD_SENSORS_ACCELERATION_SCENE_H

// The World's ray-tracing scene (docs/design/05-world.md §5.4, docs/design/19-rhi-ray-tracing.md, A-92):
// - shape: a bottom-level structure with its faces' attributes (class, reflectivity, normal), built once and
//   compacted, then immutable. shape_builder builds them, several per submission.
// - tile_shapes: the tiles' shapes, for as long as the world store keeps a tile resident, so across the runs of a
//   world. A shape is built when its tile first takes part in a traced step.
// - acceleration_scene: a run's scene and its sensor_gpu. It owns the shapes of the run's actor boxes (one per
//   extent) and contact meshes, and rebuilds the top level for each traced step: the active tiles in tile-id order,
//   the actors present at t_k in entity order, the vehicles in host-index order. An instance's id is its place in that
//   order, so two runs build from the same input (A-93).
//
// Instance masks: bit 0 for tiles and actors, bits 1 to 7 one per hosted vehicle by host index. With more than seven
// hosts the vehicles share the bits and their shapes are non-opaque, so a shader decides each candidate from its
// instance record (data/shaders/world/lidar/raycast_mesh.hlsl).
//
// Threads: the step executor's. It waits for the GPU, so something else must drive the RHI's completions
// (gpu_completion_thread).

#include "world/composed_state.h"
#include "world/geometry/bvh.h"
#include "world/sensors/gpu_memory.h"
#include "world/sensors/sensor_model.h"
#include "world/step_wiring.h"
#include "world/tile_source.h"

#include "avis/error.h"
#include "avis/rhi/command_list.h"
#include "avis/rhi/queue.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/resources.h"
#include "avis/rhi/synchronization.h"
#include "avis/world_asset/class_table.h"

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace avis::rhi
{
    class render_hardware_interface;
} // namespace avis::rhi

namespace avis::world::sensors
{
    // ---- What a ray sees

    inline constexpr std::uint8_t static_mask = 0x01; // tiles and actors
    inline constexpr std::size_t vehicle_mask_bits = 7;
    inline constexpr std::uint32_t no_host = 0xFFFF'FFFF;

    // The vehicle's instance mask: its bit, shared from the eighth host on
    constexpr std::uint8_t vehicle_mask(const std::size_t host_index) noexcept
    {
        return static_cast<std::uint8_t>(2u << (host_index % vehicle_mask_bits));
    }

    constexpr bool vehicles_share_bits(const std::size_t host_count) noexcept
    {
        return host_count > vehicle_mask_bits;
    }

    struct ray_visibility
    {
        std::uint8_t mask = static_mask;
        // With shared bits the mask can't tell the vehicles apart: the shader rejects own_host's and those of groups
        // the sensor doesn't see
        bool reject_candidates = false;
        std::uint32_t own_host = no_host; // the vehicle that isn't seen
        std::uint32_t group = visibility_group::every_index;
    };

    // The rays of host `host_index`'s sensor: the static world, the actors, and the vehicles its group sees, without
    // its own when skip_own_vehicle is set. An index past the vehicles is nobody's (a capture): it sees every group.
    ray_visibility visible_from(const composed_state& state, std::size_t host_index, bool skip_own_vehicle) noexcept;

    // ---- Shapes

    // The RHI views the scene takes (05 §2.2)
    struct acceleration_views
    {
        explicit acceleration_views(rhi::render_hardware_interface& hardware_interface) noexcept;

        rhi::resources memory;
        rhi::command_lists lists;
        rhi::queue<rhi::queue_type::compute> queue;
        rhi::ray_tracing tracing;
        rhi::synchronization synchronization;
    };

    // A face as the shaders read it: 8 bytes
    struct face_record
    {
        std::uint32_t attributes = 0; // class in bits 0–7, reflectivity in bits 8–15
        std::uint32_t normal = 0; // pack_normal
    };
    static_assert(sizeof(face_record) == 8);

    constexpr std::uint32_t
        pack_attributes(const world_asset::class_id class_id, const std::uint8_t reflectivity) noexcept
    {
        return class_id | (static_cast<std::uint32_t>(reflectivity) << 8);
    }

    // The class's default reflectivity
    std::uint32_t pack_class(world_asset::class_id class_id) noexcept;

    // A unit vector as two snorm16 of the octahedral map, x in the low half
    std::uint32_t pack_normal(const Eigen::Vector3d& unit) noexcept;

    struct shape_geometry
    {
        std::vector<Eigen::Vector3f> positions;
        std::vector<std::uint32_t> indices; // three per face
        std::vector<face_record> faces;
        bool opaque = true;
        std::string name;
    };

    // A tile's, with its faces' classes and reflectivities
    shape_geometry tile_geometry(const resident_tile& tile);

    // An entity's mesh; the class and reflectivity are its instances'
    shape_geometry entity_geometry(const geometry::mesh_bvh& mesh, std::string name, bool opaque);

    struct shape
    {
        gpu_structure structure;
        gpu_buffer faces; // face_record per face
        std::uint32_t face_count = 0;
    };

    using shape_handle = std::shared_ptr<const shape>;

    // Builds and compacts a shape per geometry, in order; null for one without faces. Waits for the builds; the
    // compactions are submitted.
    result<std::vector<shape_handle>>
        build_shapes(acceleration_views& views, std::span<const shape_geometry> geometries);

    class tile_shapes
    {
    public:
        explicit tile_shapes(const acceleration_views& views) noexcept : views_{ views } {}

        // Builds the missing shapes of `tiles`, and forgets those of tiles that are gone
        result<void> require(std::span<const tile_handle> tiles);

        // Null for a tile without faces, or one not required
        shape_handle find(const tile_handle& tile) const;

        std::size_t size() const noexcept
        {
            return shapes_.size();
        }

    private:
        acceleration_views views_;
        // By the tile: a weak pointer keeps its identity after it's gone
        std::map<std::weak_ptr<const resident_tile>, shape_handle, std::owner_less<>> shapes_;
    };

    // ---- The run's scene

    // What an instance is, by its id
    struct scene_instance
    {
        enum class kind : std::uint8_t
        {
            tile,
            actor,
            vehicle
        };

        kind what = kind::tile;
        geo::cell_id tile; // a tile's
        network::protocol::entity_id entity = network::protocol::no_entity; // an actor's or a vehicle's
    };

    class acceleration_scene final : public sensor_gpu
    {
    public:
        // `tiles` outlives the scene
        acceleration_scene(const acceleration_views& views, tile_shapes& tiles, const wired_run& run);

        // The top level of `state` and what `record` records, in one submission, waited for. Shapes that are missing
        // are built first, in submissions of their own.
        result<void> submit(const composed_state& state, const record_function& record) override;

        // The last submission's instances, by instance id
        std::span<const scene_instance> instances() const noexcept
        {
            return instances_;
        }

    private:
        struct actor_shape
        {
            Eigen::Vector3f extent = Eigen::Vector3f::Zero();
            std::uint32_t attributes = 0;
        };

        using extent_key = std::array<float, 3>;

        result<void> require_entities(const composed_state& state);
        result<void> reserve(std::size_t instance_count);

        acceleration_views views_;
        tile_shapes* tiles_;
        std::vector<actor_shape> actors_; // by actor index
        std::vector<std::shared_ptr<const geometry::mesh_bvh>> contact_meshes_; // by host index; may be null
        std::map<extent_key, shape_handle> boxes_; // the actors' shapes, by extent
        std::vector<shape_handle> vehicles_; // by host index, once built
        bool vehicles_built_ = false;

        std::size_t capacity_ = 0; // instances the buffers and the top level hold
        gpu_buffer packed_instances_; // upload
        gpu_buffer records_; // upload
        gpu_buffer scratch_;
        gpu_structure top_level_;
        std::vector<scene_instance> instances_;
    };
} // namespace avis::world::sensors

#endif
