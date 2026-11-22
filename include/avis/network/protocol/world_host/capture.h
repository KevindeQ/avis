#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_CAPTURE_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_CAPTURE_H

// A one-shot capture against the committed state, for the Workbench and offline tools (docs/design/02a-world-host-
// protocol.md §9; docs/tasks/13-network.md §13.12). Refused for hosts. The payloads are fetched from the reply's keys:
// the sample as its kind's message (sensor_payloads.h), the recorded frame as a camera_image or lidar_points.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/network/serializer.h"

#include <optional>
#include <string>
#include <vector>

namespace avis::network::protocol::world_host
{
    struct capture_request
    {
        static constexpr message_type type = message_type::capture_request;

        sensor_kind kind = sensor_kind::camera;
        std::string model;
        pose world_pose; // the sensor frame in the run frame: the binding is always world
        world_host::kind_parameters kind_parameters; // the alternative of kind
        std::string parameters; // YAML text, validated by the model's schema
        bool recorded_frame = false; // also the recorded frame of the sensor at that time (05 §8.5)

        template<typename View>
        void serialize(View& view)
        {
            view.field(kind);
            view.field(model);
            view.field(world_pose);
            field_kind_parameters(view, kind, kind_parameters);
            view.field(parameters);
            view.field(recorded_frame);
        }
    };

    // Kept by the World until the next capture or unload
    struct capture_reply
    {
        static constexpr message_type type = message_type::capture_reply;

        request_status status = request_status::ok;
        std::vector<diagnostic> diagnostics;
        sensor_sample_header header; // the sample's; not part of any step's commit
        std::string capture_id;
        std::string sample_key; // keys::capture_payload(…, sample)
        std::optional<std::string> recorded_key; // when recorded_frame was asked for and exists

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(diagnostics);
            view.field(header);
            view.field(capture_id);
            view.field(sample_key);
            view.field(recorded_key);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
