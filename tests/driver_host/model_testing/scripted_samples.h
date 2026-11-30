#ifndef AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_SCRIPTED_SAMPLES_H
#define AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_SCRIPTED_SAMPLES_H

// Sensor samples for a model's tests (docs/design/05a-driver-host.md §2.1): each sensor's capture is a function of the
// step and the vehicle's state, so a run repeats. Cameras come with task 22.

#include "driver_host/model/sensor_sample_view.h"
#include "driver_host/model/types.h"

#include <Eigen/Core>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace avis::driver_host::model_testing
{
    // A lidar's points with the channels a test fills in; the views point into it
    struct scripted_lidar
    {
        std::vector<Eigen::Vector3f> positions; // sensor frame
        std::vector<std::uint8_t> intensity;
        std::vector<std::uint8_t> ring;
        std::vector<model::color> colors;
        std::vector<std::int32_t> time_offsets;
        std::vector<std::uint16_t> labels;
    };

    struct scripted_sample
    {
        model::sample_status status = model::sample_status::ok;
        std::string status_message;
        std::optional<std::int64_t> capture_end_time_ns;
        std::variant<std::monostate, scripted_lidar, model::gnss_imu_record> payload;
    };

    struct scripted_sensor
    {
        model::sensor_info info;
        std::uint64_t every_steps = 1; // a capture is due at step 0 and every so many steps
        std::function<scripted_sample(std::uint64_t step, const model::vehicle_state& vehicle)> capture;
    };

    class scripted_samples
    {
    public:
        void add(scripted_sensor sensor)
        {
            sensors_.push_back(std::move(sensor));
        }

        // As the context gives them
        std::vector<model::sensor_info> infos() const;

        // A step's samples in the sensors' order, without those that aren't due. Valid until the next call.
        std::span<const model::sensor_sample_view> capture(std::uint64_t step, const model::vehicle_state& vehicle);

    private:
        std::vector<scripted_sensor> sensors_;
        std::vector<scripted_sample> samples_;
        std::vector<model::sensor_sample_view> views_;
    };

    // A lidar `height` above the vehicle's frame that sees the flat plane around it: `rings` circles of `columns`
    // points, with intensity and ring
    scripted_sensor plane_lidar(
        std::string name, float height = 1.8f, std::uint64_t every_steps = 1, int rings = 4, int columns = 32);

    // The vehicle's own state, without noise
    scripted_sensor exact_gnss_imu(std::string name, std::uint64_t every_steps = 1);
} // namespace avis::driver_host::model_testing

#endif
