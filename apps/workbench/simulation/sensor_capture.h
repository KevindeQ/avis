#ifndef AVIS_WORKBENCH_SIMULATION_SENSOR_CAPTURE_H
#define AVIS_WORKBENCH_SIMULATION_SENSOR_CAPTURE_H

// One-shot lidar captures (docs/design/12-workbench.md §11.1, 02a §9, 05 §8.5; docs/tasks/12-workbench.md §12.28):
// "what would it see from here", and the sensor check against the recorded frame.
//
// - request_capture sends `capture` to the World and fetches the payloads from the reply's keys: the sample, and the
//   recorded frame when it was asked for and the World has one.
// - capture_geometry turns a result into a helper's geometry in world coordinates: the synthetic points in one colour
//   (chunk 0), the recorded ones in another (chunk 1). The helper is the Workbench's, never part of the run.
//
// Threads: any; the sender completes on the IO context.

#include "simulation/simulation_endpoint.h"

#include "avis/any_sender_of.h"
#include "avis/error.h"
#include "avis/network/protocol/world_host/capture.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/scene/components/driver.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace avis::workbench::simulation
{
    // The helper's name for a capture from the camera, and for the sensor check
    inline constexpr std::string_view capture_helper_name = "capture";
    inline constexpr std::string_view sensor_check_helper_name = "sensor check";

    // sRGB: the synthetic points and the recorded ones (05 §8.5's two colours)
    inline constexpr std::array<std::uint8_t, 4> synthetic_points_color{ 0, 200, 255, 255 };
    inline constexpr std::array<std::uint8_t, 4> recorded_points_color{ 255, 140, 0, 255 };

    struct capture_result
    {
        network::protocol::world_host::capture_reply reply;
        std::optional<network::protocol::world_host::lidar_points> sample; // when the reply is ok
        std::optional<network::protocol::world_host::lidar_points> recorded; // when asked for and offered
    };

    // A lidar capture request with the kind's default parameters
    network::protocol::world_host::capture_request lidar_capture_request(
        std::string model,
        const network::protocol::pose& world_pose,
        std::string parameters = {},
        bool recorded_frame = false);

    // The capture and its payloads. A refusal completes with the reply alone; a payload that can't be fetched is the
    // sender's error.
    any_sender_of<capture_result>
        request_capture(std::shared_ptr<world_endpoint> world, network::protocol::world_host::capture_request request);

    // The points in world coordinates, synthetic in chunk 0 and recorded in chunk 1. Fails when a payload doesn't
    // decode.
    result<scene::components::belief_geometry> capture_geometry(const capture_result& result);
} // namespace avis::workbench::simulation

#endif
