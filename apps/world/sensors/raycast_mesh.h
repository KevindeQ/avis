#ifndef AVIS_WORLD_SENSORS_RAYCAST_MESH_H
#define AVIS_WORLD_SENSORS_RAYCAST_MESH_H

// raycast_mesh (docs/design/05-world.md §8.1, D-262): a lidar on the GPU, one inline ray query per beam against the
// step's top level (acceleration_scene.h, data/shaders/world/lidar/raycast_mesh.hlsl).
//
// - Beams: `elevations` rings and 360° of azimuths, counterclockwise from the sensor's x axis. Beam i is azimuth
//   i / rings, ring i % rings; a sweep's points are in beam order, without the beams that returned nothing. All of a
//   sweep is at t_k (time_offset 0).
// - A ray starts at the sensor, so a surface nearer than min_range blocks it and gives no return.
// - The point is the beam's direction times the range, in the sensor frame, so it doesn't carry the run frame's f32
//   rounding twice.
// - Intensity: 255 × gain × ring gain × reflectivity × cos θ / r^p, rounded and clamped to a u8.
// - Noise and dropout draw from a hash of (sensor seed, step, beam), so a sample depends on nothing else.

#include "world/composed_state.h"
#include "world/sensors/gpu_memory.h"
#include "world/sensors/sensor_model.h"
#include "world/sensors/sensor_model_registry.h"

#include "avis/error.h"
#include "avis/graphics/shader_library.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/rhi/pipeline.h"
#include "avis/rhi/resources.h"

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::rhi
{
    class render_hardware_interface;
} // namespace avis::rhi

namespace avis::world::sensors
{
    inline constexpr std::size_t maximum_rings = 128;
    inline constexpr double minimum_azimuth_resolution_deg = 0.05; // 7,200 azimuths: the largest sweep fits a sample

    // Effective: the preset's values filled in
    struct raycast_mesh_parameters
    {
        std::string preset = "hdl64e";
        std::vector<double> elevations_deg; // per ring
        std::uint32_t azimuth_count = 0;
        double min_range = 0.0;
        double max_range = 0.0;
        double range_noise = 0.0; // 1σ, m
        double dropout = 0.0; // probability
        double gain = 1.0;
        double range_exponent = 0.0;
        std::vector<double> ring_gains; // per ring

        network::protocol::world_host::lidar_encoding encoding =
            network::protocol::world_host::lidar_encoding::quantized16;
        network::protocol::world_host::lidar_channels channels = network::protocol::world_host::lidar_channels::none;

        std::size_t beam_count() const noexcept
        {
            return elevations_deg.size() * azimuth_count;
        }
    };

    // What the parameters (YAML text, checked against the schema) come to on a world with or without reflectivity, and
    // what can't be honoured. Resolving the effective parameters again gives them again.
    result<raycast_mesh_parameters> resolve_raycast_mesh(
        std::string_view parameters,
        const network::protocol::world_host::lidar_kind_parameters& kind_parameters,
        bool world_has_reflectivity,
        std::vector<std::string>& warnings);

    // As the subscription's reply gives them
    std::string to_yaml(const raycast_mesh_parameters& parameters);

    // A beam's unit direction in the sensor frame
    Eigen::Vector3d beam_direction(const raycast_mesh_parameters& parameters, std::size_t beam);

    // What every raycast_mesh shares; made once per device, since the RHI keeps pipelines
    struct raycast_mesh_gpu
    {
        rhi::resources memory;
        rhi::compute_pipeline_handle pipeline;

        static result<raycast_mesh_gpu>
            create(rhi::render_hardware_interface& hardware_interface, const graphics::shader_library& shaders);
    };

    // A beam's result, as the shader writes it
    struct beam_return
    {
        static constexpr std::uint32_t no_index = 0xFFFF'FFFF;

        float range = -1.0F; // negative for no return
        std::uint32_t instance = no_index; // acceleration_scene::instances
        std::uint32_t face = no_index;
        std::uint32_t label_intensity = 0; // label in bits 0–15, intensity in bits 16–23

        bool hit() const noexcept
        {
            return range >= 0.0F;
        }

        std::uint16_t label() const noexcept
        {
            return static_cast<std::uint16_t>(label_intensity & 0xFFFF);
        }

        std::uint8_t intensity() const noexcept
        {
            return static_cast<std::uint8_t>(label_intensity >> 16);
        }
    };
    static_assert(sizeof(beam_return) == 16);

    class raycast_mesh final : public gpu_sensor_model
    {
    public:
        // skip_own_vehicle: the sensor's rays don't see its host's vehicle
        static result<std::unique_ptr<raycast_mesh>> create(
            const raycast_mesh_gpu& gpu, raycast_mesh_parameters parameters, std::uint64_t seed, bool skip_own_vehicle);

        result<void> record_gpu_work(const sensor_capture& capture, const sensor_pass& pass) override;
        result<sensor_output> finish(const sensor_capture& capture) override;

        // The last finished sweep, by beam (tests)
        std::span<const beam_return> returns() const;

    private:
        raycast_mesh(
            const raycast_mesh_gpu& gpu,
            raycast_mesh_parameters parameters,
            std::uint64_t seed,
            bool skip_own_vehicle) noexcept;

        raycast_mesh_gpu gpu_;
        raycast_mesh_parameters parameters_;
        std::uint64_t seed_;
        bool skip_own_vehicle_;
        std::vector<Eigen::Vector3f> directions_; // by beam, sensor frame
        gpu_buffer constants_; // upload
        gpu_buffer rings_; // upload: small, read per beam from the cache
        gpu_buffer azimuths_; // upload
        gpu_buffer returns_; // GPU
        gpu_buffer readback_;
    };

    // Without `gpu`, the model can't be created
    sensor_model_descriptor raycast_mesh_descriptor(const std::optional<raycast_mesh_gpu>& gpu);
} // namespace avis::world::sensors

#endif
