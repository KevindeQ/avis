#include "world/sensors/ideal_gnss_imu.h"

#include "world/subscriptions.h"
#include "yaml_reading/yaml_reading.h"

#include "avis/geo/geodetic.h"
#include "avis/simulation/random.h"

#include <Eigen/Geometry>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <memory>
#include <numbers>
#include <utility>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        // No fix_type none: the record always has a position
        constexpr std::string_view parameters_schema = R"(avis_parameters: 1
fields:
  fix_type:
    type: enum
    values: [autonomous, differential, rtk_float, rtk_fixed, dead_reckoning]
    default: rtk_fixed
    description: "The fix type every sample reports"
  noise:
    type: map
    description: "1 sigma of each value's noise; 0 for none"
    fields:
      position_horizontal: { type: number, default: 0.0, minimum: 0.0, unit: m }
      position_vertical: { type: number, default: 0.0, minimum: 0.0, unit: m }
      velocity: { type: number, default: 0.0, minimum: 0.0, unit: m/s }
      attitude: { type: number, default: 0.0, minimum: 0.0, unit: rad }
      heading: { type: number, default: 0.0, minimum: 0.0, unit: rad }
      angular_rate: { type: number, default: 0.0, minimum: 0.0, unit: rad/s }
      specific_force: { type: number, default: 0.0, minimum: 0.0, unit: m/s^2 }
)";

        constexpr std::array<std::pair<std::string_view, wh::gnss_fix_type>, 5> fix_types{ {
            { "autonomous", wh::gnss_fix_type::autonomous },
            { "differential", wh::gnss_fix_type::differential },
            { "rtk_float", wh::gnss_fix_type::rtk_float },
            { "rtk_fixed", wh::gnss_fix_type::rtk_fixed },
            { "dead_reckoning", wh::gnss_fix_type::dead_reckoning },
        } };

        Eigen::Quaterniond orientation_of(const protocol::vehicle_state& state)
        {
            return state.pose.orientation.cast<double>().normalized();
        }

        // Standard normal values by Box–Muller, since std::normal_distribution's are the library's choice (random.h)
        class gaussian
        {
        public:
            explicit gaussian(const std::uint64_t seed) noexcept : engine_{ seed } {}

            double value() noexcept
            {
                const double u = (static_cast<double>(engine_()) + 1.0) * 0x1p-32; // (0, 1]
                const double v = static_cast<double>(engine_()) * 0x1p-32; // [0, 1)
                return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * std::numbers::pi * v);
            }

            Eigen::Vector3d vector() noexcept
            {
                const double x = value();
                const double y = value();
                const double z = value();
                return { x, y, z };
            }

        private:
            simulation::pcg32 engine_;
        };

        Eigen::Quaterniond rotation_by(const Eigen::Vector3d& vector)
        {
            const double angle = vector.norm();
            return angle > 0.0 ? Eigen::Quaterniond{ Eigen::AngleAxisd{ angle, vector / angle } } :
                                 Eigen::Quaterniond::Identity();
        }

        // The distance from a point to the segment from a to b
        double distance_to_segment(const Eigen::Vector2d& point, const Eigen::Vector2d& a, const Eigen::Vector2d& b)
        {
            const Eigen::Vector2d along = b - a;
            const double length = along.squaredNorm();
            const double t = length > 0.0 ? std::clamp((point - a).dot(along) / length, 0.0, 1.0) : 0.0;
            return (point - (a + t * along)).norm();
        }

        Eigen::Vector2d horizontal(const Eigen::Vector3d& v)
        {
            return v.head<2>();
        }

        Eigen::Vector3f uniform(const double sigma)
        {
            return Eigen::Vector3f::Constant(static_cast<float>(sigma));
        }

        // Into [0, 2π)
        double wrapped(const double angle)
        {
            constexpr double turn = 2.0 * std::numbers::pi;
            const double remainder = std::fmod(angle, turn);
            const double positive = remainder < 0.0 ? remainder + turn : remainder;
            return positive < turn ? positive : 0.0; // a tiny negative angle rounds up to a whole turn
        }
    } // namespace

    result<ideal_gnss_imu_parameters> parse_ideal_gnss_imu_parameters(const std::string_view effective_parameters)
    {
        YAML::Node node;
        try
        {
            node = YAML::Load(std::string{ effective_parameters });
        }
        catch (const std::exception&)
        {
            return std::unexpected{ make_error(std::current_exception()) };
        }
        ideal_gnss_imu_parameters parameters;
        const yaml_reading::reader reader{ "ideal_gnss_imu" };
        yaml_reading::section root{ reader, node, "parameters" };
        root.read_choice("fix_type", parameters.fix_type, fix_types);
        yaml_reading::section noise = root.child("noise");
        const auto read_sigma = [&](const std::string_view key, double& target)
        {
            const YAML::Node given = noise.given(key);
            if (noise.failed() || !yaml_reading::is_given(given))
            {
                return;
            }
            auto value = reader.number(given, noise.path_of(key));
            if (!value)
            {
                noise.fail(std::move(value).error());
                return;
            }
            target = *value;
        };
        read_sigma("position_horizontal", parameters.position_horizontal);
        read_sigma("position_vertical", parameters.position_vertical);
        read_sigma("velocity", parameters.velocity);
        read_sigma("attitude", parameters.attitude);
        read_sigma("heading", parameters.heading);
        read_sigma("angular_rate", parameters.angular_rate);
        read_sigma("specific_force", parameters.specific_force);
        for (yaml_reading::section* section : { &root, &noise })
        {
            if (auto failure = section->take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
        }
        return parameters;
    }

    std::optional<motion_disagreement> compare_motion(
        const protocol::vehicle_state& previous, const protocol::vehicle_state& current, const std::int64_t timestep_ns)
    {
        if (current.discontinuity || timestep_ns <= 0 ||
            current.simulation_time_ns - previous.simulation_time_ns != timestep_ns)
        {
            return std::nullopt;
        }
        const double dt = static_cast<double>(timestep_ns) * 1e-9;
        const Eigen::Quaterniond before = orientation_of(previous);
        const Eigen::Quaterniond after = orientation_of(current);
        const Eigen::Vector3d velocity_before = before * previous.linear_velocity;
        const Eigen::Vector3d velocity_after = after * current.linear_velocity;

        const Eigen::Vector3d moved = (current.pose.position - previous.pose.position) / dt;
        const Eigen::Vector3d accelerated = (velocity_after - velocity_before) / dt;
        const Eigen::AngleAxisd turned{ before.conjugate() * after }; // an angle in [0, π], whatever the signs
        const double yaw_rate = turned.angle() * turned.axis().z() / dt;
        const auto [lowest, highest] = std::minmax(previous.angular_velocity.z(), current.angular_velocity.z());
        return motion_disagreement{
            .velocity_mps =
                distance_to_segment(horizontal(moved), horizontal(velocity_before), horizontal(velocity_after)),
            .yaw_rate_radps = std::abs(yaw_rate - std::clamp(yaw_rate, lowest, highest)),
            .acceleration_mps2 = distance_to_segment(
                horizontal(accelerated),
                horizontal(before * previous.acceleration),
                horizontal(after * current.acceleration)),
        };
    }

    ideal_gnss_imu::ideal_gnss_imu(
        const ideal_gnss_imu_parameters& parameters,
        const geo::run_frame& frame,
        const std::int64_t timestep_ns,
        const std::uint64_t seed) noexcept :
        parameters_{ parameters },
        frame_{ frame },
        run_to_ecef_{ geo::anchor_frame(frame.anchor) },
        timestep_ns_{ timestep_ns },
        seed_{ seed }
    {}

    std::vector<std::string> ideal_gnss_imu::check(const sensor_capture& capture)
    {
        std::optional<motion_disagreement> compared;
        if (capture.previous != nullptr)
        {
            compared = compare_motion(
                capture.previous->vehicles[capture.host_index].state,
                capture.state.vehicles[capture.host_index].state,
                timestep_ns_);
        }
        const motion_disagreement found = compared.value_or(motion_disagreement{});

        std::vector<std::string> warnings;
        const auto judge = [&](bool& disagrees,
                               const double distance,
                               const double tolerance,
                               const std::string_view field,
                               const std::string_view unit,
                               const std::string_view against)
        {
            const bool now = distance > tolerance;
            if (now && !disagrees)
            {
                warnings.push_back(
                    std::format(
                        "the reported {} is {:.3f} {} from {}, more than {} {}",
                        field,
                        distance,
                        unit,
                        against,
                        tolerance,
                        unit));
            }
            disagrees = now;
        };
        judge(
            velocity_disagrees_,
            found.velocity_mps,
            velocity_tolerance_mps,
            "linear_velocity",
            "m/s",
            "the poses' motion");
        judge(
            yaw_rate_disagrees_,
            found.yaw_rate_radps,
            yaw_rate_tolerance_radps,
            "angular_velocity",
            "rad/s",
            "the poses' turn");
        judge(
            acceleration_disagrees_,
            found.acceleration_mps2,
            acceleration_tolerance_mps2,
            "acceleration",
            "m/s²",
            "the reported velocities' change");
        return warnings;
    }

    result<sensor_output> ideal_gnss_imu::produce(const sensor_capture& capture)
    {
        const protocol::vehicle_state& vehicle = capture.state.vehicles[capture.host_index].state;
        const Eigen::Quaterniond vehicle_to_run = orientation_of(vehicle);
        const Eigen::Quaterniond& attitude = capture.pose.rotation;
        const Eigen::Vector3d& position = capture.pose.translation;

        // The motion of the sensor's place on the rigid vehicle, in the vehicle frame and then the run frame
        const Eigen::Vector3d lever = vehicle_to_run.conjugate() * Eigen::Vector3d{ position - vehicle.pose.position };
        const Eigen::Vector3d& rate = vehicle.angular_velocity;
        Eigen::Vector3d angular_acceleration = Eigen::Vector3d::Zero();
        if (capture.previous != nullptr && !vehicle.discontinuity)
        {
            const protocol::vehicle_state& before = capture.previous->vehicles[capture.host_index].state;
            const std::int64_t elapsed_ns = vehicle.simulation_time_ns - before.simulation_time_ns;
            if (elapsed_ns > 0)
            {
                angular_acceleration = (rate - before.angular_velocity) / (static_cast<double>(elapsed_ns) * 1e-9);
            }
        }
        const Eigen::Vector3d velocity =
            vehicle_to_run * Eigen::Vector3d{ vehicle.linear_velocity + rate.cross(lever) };
        const Eigen::Vector3d acceleration =
            vehicle_to_run *
            Eigen::Vector3d{ vehicle.acceleration + angular_acceleration.cross(lever) + rate.cross(rate.cross(lever)) };

        // Up and north at the sensor
        const geo::geodetic place = geo::anchor_to_geodetic(position, frame_.anchor);
        const Eigen::Vector3d up = run_to_ecef_.rotation.conjugate() * geo::up_direction(place);
        const Eigen::Vector3d forward =
            geo::enu_basis(place).transpose() * run_to_ecef_.apply_direction(attitude * Eigen::Vector3d::UnitX());

        const Eigen::Vector3d angular_rate = attitude.conjugate() * Eigen::Vector3d{ vehicle_to_run * rate };
        const Eigen::Vector3d specific_force =
            attitude.conjugate() * Eigen::Vector3d{ acceleration + gravity_mps2 * up };

        // Every value is drawn whatever its σ, so changing one leaves the others' noise as it was
        gaussian noise{ simulation::mix_seed(seed_, capture.state.step_index) };
        const Eigen::Vector3d position_sigma{ parameters_.position_horizontal,
                                              parameters_.position_horizontal,
                                              parameters_.position_vertical };
        const Eigen::Vector3d position_noise = noise.vector().cwiseProduct(position_sigma);
        const Eigen::Vector3d velocity_noise = noise.vector() * parameters_.velocity;
        const Eigen::Vector3d attitude_noise = noise.vector() * parameters_.attitude;
        const double heading_noise = noise.value() * parameters_.heading;
        const Eigen::Vector3d rate_noise = noise.vector() * parameters_.angular_rate;
        const Eigen::Vector3d force_noise = noise.vector() * parameters_.specific_force;

        wh::gnss_imu_record record;
        record.position_run = position + position_noise;
        const geo::geodetic measured = geo::anchor_to_geodetic(record.position_run, frame_.anchor);
        record.position_wgs84 = { measured.latitude_deg, measured.longitude_deg, measured.height_m };
        record.velocity = velocity + velocity_noise;
        record.attitude = (attitude * rotation_by(attitude_noise)).normalized();
        record.heading = wrapped(std::atan2(forward.x(), forward.y()) + heading_noise);
        record.angular_rate = angular_rate + rate_noise;
        record.specific_force = specific_force + force_noise;
        record.position_accuracy = position_sigma.cast<float>();
        record.velocity_accuracy = uniform(parameters_.velocity);
        record.attitude_accuracy = uniform(parameters_.attitude);
        record.heading_accuracy = static_cast<float>(parameters_.heading);
        record.angular_rate_accuracy = uniform(parameters_.angular_rate);
        record.specific_force_accuracy = uniform(parameters_.specific_force);
        record.fix_type = parameters_.fix_type;

        sensor_output output;
        output.payload = std::move(record);
        output.warnings = check(capture);
        return output;
    }

    sensor_model_descriptor ideal_gnss_imu_descriptor()
    {
        sensor_model_descriptor descriptor;
        descriptor.info.name = "ideal_gnss_imu";
        descriptor.info.version = "1";
        descriptor.info.kind = wh::sensor_kind::gnss_imu;
        descriptor.info.pose_bindings = { wh::pose_binding::vehicle };
        descriptor.info.parameters_schema = parameters_schema;
        descriptor.info.default_rate_hz = 50.0F;
        descriptor.create = [](const sensor_creation& creation) -> result<sensor_model>
        {
            auto parameters = parse_ideal_gnss_imu_parameters(creation.sensor.parameters);
            if (!parameters)
            {
                return std::unexpected{ std::move(parameters).error() };
            }
            std::unique_ptr<cpu_sensor_model> model = std::make_unique<ideal_gnss_imu>(
                *parameters, creation.frame, creation.timestep_ns, creation.sensor.seed);
            return sensor_model{ std::move(model) };
        };
        return descriptor;
    }
} // namespace avis::world::sensors
