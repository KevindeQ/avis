#include "world/sensors/sample_framing.h"

#include "avis/network/framing.h"

#include <utility>
#include <variant>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        sample_payload empty_payload(const wh::sensor_kind kind)
        {
            switch (kind)
            {
            case wh::sensor_kind::camera:
                return wh::camera_image{};
            case wh::sensor_kind::lidar:
                return wh::lidar_points{};
            case wh::sensor_kind::gnss_imu:
                return wh::gnss_imu_record{};
            }
            return wh::gnss_imu_record{};
        }

        protocol::pose to_pose(const geo::rigid_transform& transform)
        {
            return { .position = transform.translation, .orientation = transform.rotation.cast<float>().normalized() };
        }
    } // namespace

    result<captured_frame> frame_sample(
        sensor_output& output,
        const run_sensor& sensor,
        const composed_state& state,
        const geo::rigid_transform& capture_pose,
        const std::uint64_t sequence)
    {
        if (!output.payload)
        {
            output.status = wh::sample_status::no_data;
        }
        captured_frame framed{ .header = { .sensor_id = sensor.sensor_id,
                                           .kind = sensor.kind,
                                           .model = sensor.model,
                                           .step_index = state.step_index,
                                           .capture_time_ns = state.simulation_time_ns,
                                           .capture_end_time_ns = std::nullopt,
                                           .sensor_pose = to_pose(output.pose.value_or(capture_pose)),
                                           .status = output.status,
                                           .status_message = output.status_message },
                               .frame = {} };
        sample_payload payload = output.payload ? std::move(*output.payload) : empty_payload(sensor.kind);
        auto frame = std::visit(
            [&](auto& message)
            {
                message.header = framed.header;
                return network::encode_message(sequence, message);
            },
            payload);
        if (!frame)
        {
            return std::unexpected{ std::move(frame).error() };
        }
        framed.frame = std::move(*frame);
        return framed;
    }
} // namespace avis::world::sensors
