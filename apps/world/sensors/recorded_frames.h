#ifndef AVIS_WORLD_SENSORS_RECORDED_FRAMES_H
#define AVIS_WORLD_SENSORS_RECORDED_FRAMES_H

// recorded_frames (docs/design/05-world.md §8.4): the recorded lidar sweeps of the main drive's sequence pack, for a
// vehicle that follows the recording (05a §7's recorded_trajectory model). Camera images come with task 22.
//
// - The pack is <root>/<recording id> under the World's dataset roots, its lidar the rig's packed one (or the one the
//   `sensor` parameter names). What isn't there refuses the subscription.
// - A capture at t_k serves the sweep nearest to it on the recording's clock (t = 0 is the window's start; the earlier
//   one of two as near), unchanged but for the encoding. None within the sweeps' period is no_data.
// - A sample's sensor_pose is where the sweep was measured: the recorded vehicle pose at the sweep's time with the
//   rig's extrinsics. Its time offsets count from t_k, so they say when, too.
// - A vehicle more than 5 cm or 1° from the recorded pose at t_k, or a mount as far from the rig's, is degraded, and
//   so is a step or a sweep without a recorded pose (the world's recorded_drive route, which the setup has to list).

#include "world/sensors/sensor_model.h"
#include "world/sensors/sensor_model_registry.h"

#include "avis/dataset/blob_reader.h"
#include "avis/error.h"
#include "avis/geo/frames.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/world_asset/actors.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world::sensors
{
    inline constexpr double recorded_position_tolerance_m = 0.05;
    inline constexpr double recorded_rotation_tolerance_deg = 1.0;

    // A recorded lidar, opened
    struct recorded_lidar
    {
        std::string sensor; // its id in the rig
        geo::rigid_transform extrinsics; // sensor → vehicle
        network::protocol::world_host::lidar_channels channels = network::protocol::world_host::lidar_channels::none;
        dataset::blob_reader sweeps;
        std::int64_t period_ns = 0; // between two sweeps, on average

        // The sweep nearest to a time on the recording's clock, within a period
        std::optional<std::size_t> nearest(std::int64_t time_ns) const noexcept;
    };

    // The recording's lidar; an empty `sensor` is the only packed one. invalid_configuration for a recording that's
    // under no root, a rig without it, or several without a name; the pack's errors otherwise. The structure is
    // checked, the hashes aren't (a recording has tens of gigabytes).
    result<recorded_lidar> open_recorded_lidar(
        std::span<const std::filesystem::path> dataset_roots, std::string_view recording_id, std::string_view sensor);

    // The run the sweeps are served in
    struct recorded_run
    {
        std::int64_t window_start_ns = 0; // t = 0, on the recording's clock
        std::vector<world_asset::track_sample> vehicle; // the recorded poses, in the run frame
    };

    class recorded_frames final : public cpu_sensor_model
    {
    public:
        recorded_frames(
            recorded_lidar lidar,
            recorded_run run,
            geo::rigid_transform mount,
            network::protocol::world_host::lidar_encoding encoding,
            network::protocol::world_host::lidar_channels channels);

        result<sensor_output> produce(const sensor_capture& capture) override;

    private:
        recorded_lidar lidar_;
        recorded_run run_;
        geo::rigid_transform mount_;
        network::protocol::world_host::lidar_encoding encoding_;
        network::protocol::world_host::lidar_channels channels_;
    };

    sensor_model_descriptor recorded_frames_descriptor(std::vector<std::filesystem::path> dataset_roots);
} // namespace avis::world::sensors

#endif
