#ifndef AVIS_DRIVER_HOST_MODEL_PRIVILEGED_WORLD_H
#define AVIS_DRIVER_HOST_MODEL_PRIVILEGED_WORLD_H

// What a real vehicle couldn't know (docs/design/05a-driver-host.md §2.1, §5.2, 02a §6.3, §7): the mesh itself and
// perfect perception. Every use is marked on the timeline, and a host setup may switch each off: the call then fails
// with request_error_kind::refused. Not yet in create and reset, where the vehicle isn't registered: the World answers
// request_error_kind::invalid_request. Implemented by zenoh_world_client (task 20.5) and model_testing::fake_world
// (20.10).

#include "driver_host/model/types.h"
#include "driver_host/model/world_services.h"

#include "avis/error.h"

#include <Eigen/Core>

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace avis::driver_host::model
{
    // --- world_geometry ---

    struct circle
    {
        Eigen::Vector3d centre = Eigen::Vector3d::Zero(); // run frame
        float radius = 0.0f; // m
    };

    struct corridor
    {
        std::vector<Eigen::Vector3d> polyline; // run frame
        float width = 0.0f; // m, in total
    };

    using region = std::variant<circle, corridor>;

    // --- ideal_objects ---

    enum class occlusion_mode : std::uint8_t
    {
        mesh, // an object counts only if rays from the origin reach min_visible of its box
        none
    };

    enum class object_frame : std::uint8_t
    {
        vehicle,
        run
    };

    struct object_noise
    {
        float position_stddev = 0.0f; // m
        float yaw_stddev = 0.0f; // rad
        float dropout_probability = 0.0f;
        float size_bias_stddev = 0.0f; // m, constant per track
    };

    struct ideal_objects_request
    {
        std::optional<pose> origin; // absent: the model's own vehicle
        std::optional<float> range; // m from the origin; absent: unlimited
        std::vector<std::uint8_t> classes; // ids of the class table; empty: every class
        occlusion_mode occlusion = occlusion_mode::mesh;
        float min_visible = 0.1f;
        object_frame frame = object_frame::vehicle;
        std::optional<object_noise> noise;
    };

    enum class object_origin : std::uint8_t
    {
        recorded_actor,
        stationary_actor,
        hosted_vehicle
    };

    struct ideal_object
    {
        std::uint64_t track_id = 0; // unique in the run
        std::uint8_t class_id = 0;
        Eigen::Vector3d centre = Eigen::Vector3d::Zero(); // in the request's frame, like the rest
        Eigen::Vector3f extent = Eigen::Vector3f::Zero(); // full size, m
        float yaw = 0.0f; // rad
        Eigen::Vector3f velocity = Eigen::Vector3f::Zero(); // over ground
        Eigen::Vector3f acceleration = Eigen::Vector3f::Zero();
        float confidence = 1.0f; // 1 without noise
        object_origin origin = object_origin::recorded_actor;
    };

    struct ideal_objects
    {
        // The state the answer is of: in advance k the one before, k − 1; in observe k, k
        std::uint64_t step_index = 0;
        std::int64_t time_ns = 0;
        std::optional<float> effective_range; // absent: unlimited
        std::vector<ideal_object> objects;
    };

    class privileged_world
    {
    public:
        virtual ~privileged_world() = default;

        // A region's tiles, by tile id; `lod` 0 for the tile level. A tile's mesh has only the faces that pass the
        // filter, maybe none.
        virtual result<std::vector<tile_handle>>
            world_geometry(const region& region, tile_filter filter, std::uint8_t lod) = 0;

        // The mesh of a handle this run got; cached by the host across steps and runs
        virtual result<std::shared_ptr<const tile_mesh>> tile(const tile_handle& handle) = 0;

        virtual result<model::ideal_objects> ideal_objects(const ideal_objects_request& request) = 0;
    };
} // namespace avis::driver_host::model

#endif
