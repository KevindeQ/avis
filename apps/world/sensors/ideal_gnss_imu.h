#ifndef AVIS_WORLD_SENSORS_IDEAL_GNSS_IMU_H
#define AVIS_WORLD_SENSORS_IDEAL_GNSS_IMU_H

// ideal_gnss_imu (docs/design/05-world.md §8.2, 02a §4.1, D-224): a navigation record from the reported vehicle state.
//
// - The record's body frame is the sensor frame (the header's sensor_pose), so a mount off the vehicle's origin gives
//   the velocity and acceleration of its own place on the rigid vehicle. The angular acceleration that needs is the
//   change of the reported angular velocity since state k−1 (zero at step 0 and at a discontinuity).
// - position_wgs84 is position_run through the run frame, its height ellipsoidal. The velocity is in the run frame.
// - The IMU part is what a real IMU measures, in the body frame: the angular rate, and the specific force
//   (acceleration minus gravity, +9.81 m/s² up at rest). Up, and the compass heading's north, are the local ones of
//   the ellipsoid at the sensor.
// - Noise: independent Gaussians with the parameters' σ, which are also the accuracies reported. Each sample has its
//   own generator, seeded with the sensor's seed and the step, so it depends on nothing else. position_wgs84 is the
//   noisy position_run's.
//
// The report is checked against the poses (compare_motion), and a quantity that starts to disagree raises one warning
// marker. Nothing is corrected: the record gives what was reported.

#include "world/sensors/sensor_model.h"
#include "world/sensors/sensor_model_registry.h"

#include "avis/error.h"
#include "avis/geo/frames.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world::sensors
{
    inline constexpr double gravity_mps2 = 9.81;

    struct ideal_gnss_imu_parameters
    {
        network::protocol::world_host::gnss_fix_type fix_type = network::protocol::world_host::gnss_fix_type::rtk_fixed;
        // 1σ
        double position_horizontal = 0.0; // m
        double position_vertical = 0.0; // m
        double velocity = 0.0; // m/s
        double attitude = 0.0; // rad
        double heading = 0.0; // rad
        double angular_rate = 0.0; // rad/s
        double specific_force = 0.0; // m/s²
    };

    // From the effective parameters (YAML text)
    result<ideal_gnss_imu_parameters> parse_ideal_gnss_imu_parameters(std::string_view effective_parameters);

    // ---- The report against the poses

    inline constexpr double velocity_tolerance_mps = 0.5;
    inline constexpr double yaw_rate_tolerance_radps = 0.1;
    inline constexpr double acceleration_tolerance_mps2 = 2.0;

    // How far the reports lie from the motion between two states, in what every vehicle on the ground reports: the
    // horizontal velocity against the positions, the yaw rate against the orientations, and the horizontal
    // acceleration against the reported velocities. Each is the distance from the derived value to the segment between
    // the two reports, so a model may integrate with either end's value or anything between. Heights and tilts aren't
    // checked: a model that keeps its vehicle on the mesh's triangles changes them in jumps it doesn't report as
    // motion.
    struct motion_disagreement
    {
        double velocity_mps = 0.0;
        double yaw_rate_radps = 0.0;
        double acceleration_mps2 = 0.0;
    };

    // nullopt when there's no motion to compare: a discontinuity, or states that aren't one step apart
    std::optional<motion_disagreement> compare_motion(
        const network::protocol::vehicle_state& previous,
        const network::protocol::vehicle_state& current,
        std::int64_t timestep_ns);

    class ideal_gnss_imu final : public cpu_sensor_model
    {
    public:
        ideal_gnss_imu(
            const ideal_gnss_imu_parameters& parameters,
            const geo::run_frame& frame,
            std::int64_t timestep_ns,
            std::uint64_t seed) noexcept;

        result<sensor_output> produce(const sensor_capture& capture) override;

    private:
        std::vector<std::string> check(const sensor_capture& capture);

        ideal_gnss_imu_parameters parameters_;
        geo::run_frame frame_;
        geo::rigid_transform run_to_ecef_;
        std::int64_t timestep_ns_;
        std::uint64_t seed_;
        // What disagreed at the last capture
        bool velocity_disagrees_ = false;
        bool yaw_rate_disagrees_ = false;
        bool acceleration_disagrees_ = false;
    };

    sensor_model_descriptor ideal_gnss_imu_descriptor();
} // namespace avis::world::sensors

#endif
