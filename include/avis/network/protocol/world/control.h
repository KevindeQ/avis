#ifndef AVIS_NETWORK_PROTOCOL_WORLD_CONTROL_H
#define AVIS_NETWORK_PROTOCOL_WORLD_CONTROL_H

// Workbench → World control (docs/design/02-communication.md §5.5–§5.7; docs/tasks/13-network.md §13.11): load, step,
// unload.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/connection.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avis::network::protocol::world
{
    // ---- load (02 §5.5)

    // The scenario's visualization.environment.sun when it overrides the main drive's sun (04 §2.2, 04a §8)
    struct sun_override
    {
        float azimuth = 0.0f; // rad
        float elevation = 0.0f; // rad
        float illuminance = 0.0f; // lux

        template<typename View>
        void serialize(View& view)
        {
            view.field(azimuth);
            view.field(elevation);
            view.field(illuminance);
        }
    };

    // A host of the scenario, in scenario order
    struct load_host
    {
        std::string host_id; // the scenario's id
        std::uint8_t host_index = 0; // the position in the scenario
        std::string spawn; // a spawn name of the world setup
        std::optional<std::string> route; // a route name
        std::string visibility_group; // default shared (05 §6.3)
        std::uint8_t debug_mode = 0; // from the host's describe

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(host_index);
            view.field(spawn);
            view.field(route);
            view.field(visibility_group);
            view.field(debug_mode);
        }
    };

    struct load_request
    {
        static constexpr message_type type = message_type::world_load_request;

        std::string scenario_name;
        std::string world_setup; // YAML text (04 §2.3)
        std::int64_t timestep_ns = 0;
        std::uint64_t random_seed = 0;
        std::optional<std::int64_t> duration_ns; // absent: the recorded time window (05 §6.4)
        std::optional<world::sun_override> sun_override;
        std::vector<load_host> hosts;

        template<typename View>
        void serialize(View& view)
        {
            view.field(scenario_name);
            view.field(world_setup);
            view.field(timestep_ns);
            view.field(random_seed);
            view.field(duration_ns);
            view.field(sun_override);
            view.field(hosts);
        }
    };

    enum class load_status : std::uint8_t
    {
        ok,
        world_not_found,
        invalid_setup,
        spawn_not_found,
        route_not_found,
        gpu_unsupported,
        load_failed
    };

    constexpr enum_range<load_status> enum_values(load_status) noexcept
    {
        return { load_status::ok, load_status::load_failed };
    }

    struct loaded_host
    {
        std::string host_id;
        entity_id vehicle_entity = no_entity; // the entity the World gives the host's vehicle
        vehicle_state initial_state; // the spawn

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(vehicle_entity);
            view.field(initial_state);
        }
    };

    struct load_reply
    {
        static constexpr message_type type = message_type::world_load_reply;

        load_status status = load_status::ok;
        std::string message;
        std::vector<diagnostic> diagnostics;
        std::string effective_world_setup; // YAML text with defaults filled in
        protocol::run_frame run_frame;
        std::uint64_t step_count = 0; // steps run from 0 to step_count − 1
        std::vector<loaded_host> hosts;

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(message);
            view.field(diagnostics);
            view.field(effective_world_setup);
            view.field(run_frame);
            view.field(step_count);
            view.field(hosts);
        }
    };

    // ---- step (02 §5.6)

    struct step_request
    {
        static constexpr message_type type = message_type::step_request;

        std::uint64_t step_index = 0;
        std::int64_t simulation_time_ns = 0; // t_k, the time at the end of the step
        std::int64_t delta_time_ns = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(simulation_time_ns);
            view.field(delta_time_ns);
        }
    };

    enum class step_status : std::uint8_t
    {
        ok,
        host_fault,
        host_unresponsive,
        host_lost,
        data_error,
        world_fault,
        not_ready,
        out_of_order,
        end_of_data
    };

    constexpr enum_range<step_status> enum_values(step_status) noexcept
    {
        return { step_status::ok, step_status::end_of_data };
    }

    struct step_fault
    {
        std::string host_id; // empty for the World's own faults
        std::string message;

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(message);
        }
    };

    // One source's scene stream range for the step (02 §7.3)
    struct source_range
    {
        std::string source; // empty for the World, else the host's id
        std::uint64_t stream_first = 0;
        std::uint64_t stream_end = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(source);
            view.field(stream_first);
            view.field(stream_end);
        }
    };

    // One sensor key's sample range for the step (02a §5.2); first == end means no sample
    struct sensor_range
    {
        std::string host_id;
        std::uint32_t sensor_id = 0;
        std::uint64_t first = 0;
        std::uint64_t end = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(sensor_id);
            view.field(first);
            view.field(end);
        }
    };

    struct process_timings
    {
        std::string process; // empty for the World, else the host's id
        phase_timings phases;

        template<typename View>
        void serialize(View& view)
        {
            view.field(process);
            view.field(phases);
        }
    };

    // The step's content travels on the scene streams and sensor keys; the result says which messages belong to it
    struct step_result
    {
        static constexpr message_type type = message_type::step_result;

        std::uint64_t step_index = 0; // echo
        step_status status = step_status::ok;
        step_fault fault; // when status ≠ ok
        std::vector<source_range> sources; // the World, then each host in host-index order
        std::vector<sensor_range> sensor_ranges;
        std::vector<process_timings> timings; // diagnostics only; excluded from determinism and --record-hashes

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(status);
            view.field(fault);
            view.field(sources);
            view.field(sensor_ranges);
            view.field(timings);
        }
    };

    // ---- unload (02 §5.7)

    using unload_request = basic_empty_request<message_type::world_unload_request>;
    using unload_reply = basic_status_reply<message_type::world_unload_reply>;
} // namespace avis::network::protocol::world

#endif
