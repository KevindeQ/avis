#ifndef AVIS_DRIVER_HOST_SAMPLE_DECODING_H
#define AVIS_DRIVER_HOST_SAMPLE_DECODING_H

// Samples as a model sees them (docs/design/02a-world-host-protocol.md §5, 05a §2): decoded on parallel workers, and
// checked against the step and the subscription, before the model is called.

#include "driver_host/model/sensor_sample_view.h"
#include "driver_host/model/types.h"
#include "driver_host/sample_receiver.h"

#include "avis/error.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::driver_host
{
    // Owns what its view points to
    struct decoded_sample
    {
        std::size_t sensor = 0; // its index in the subscriptions
        std::variant<
            network::protocol::world_host::lidar_points,
            network::protocol::world_host::gnss_imu_record,
            network::protocol::world_host::camera_image>
            message;
        std::vector<Eigen::Vector3f> positions; // a lidar's that travelled quantised
        std::vector<model::color> colors;
    };

    // Waits for the workers, so never on one. A frame of another kind or sensor than its subscription's, or of another
    // step, is protocol_error_kind::invalid_value; the message names the sensor and the sequence.
    result<std::vector<decoded_sample>> decode_samples(
        std::span<const received_sample> samples,
        std::span<const network::protocol::world_host::sensor_subscription> subscriptions,
        std::span<const network::protocol::world_host::subscribed_sensor> sensors,
        std::uint64_t step,
        std::int64_t time_ns);

    // Valid as long as `sample` and `name`
    model::sensor_sample_view view_of(const decoded_sample& sample, std::string_view name);
} // namespace avis::driver_host

#endif
