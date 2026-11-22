#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_LOCKSTEP_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_LOCKSTEP_H

// The World ↔ host lockstep (docs/design/02a-world-host-protocol.md §3.2–§3.4; docs/tasks/13-network.md §13.12):
// phase 1 advance, phase 2 observe, and the host's heartbeat.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>

#include <cstdint>
#include <string>
#include <vector>

namespace avis::network::protocol::world_host
{
    // The status of an advance or observe reply
    enum class phase_status : std::uint8_t
    {
        ok,
        host_fault, // the model or the host failed; fault_message says why
        out_of_order // a step index other than the next one or the one last answered (02a §3.5)
    };

    constexpr enum_range<phase_status> enum_values(phase_status) noexcept
    {
        return { phase_status::ok, phase_status::out_of_order };
    }

    // ---- advance (02a §3.2): integrate over (t_{k−1}, t_k] and report the vehicle at t_k

    struct advance_request
    {
        static constexpr message_type type = message_type::advance_request;

        std::uint64_t step_index = 0;
        std::int64_t simulation_time_ns = 0; // t_k
        std::int64_t delta_time_ns = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(simulation_time_ns);
            view.field(delta_time_ns);
        }
    };

    struct advance_reply
    {
        static constexpr message_type type = message_type::advance_reply;

        std::uint64_t step_index = 0; // echo
        phase_status status = phase_status::ok;
        std::string fault_message; // when status isn't ok
        protocol::vehicle_state vehicle_state; // exactly one vehicle per host (D-239)
        std::uint32_t request_count = 0; // World requests the model made in this phase (02a §6.1)
        phase_timings timings; // diagnostics only

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(status);
            view.field(fault_message);
            view.field(vehicle_state);
            view.field(request_count);
            view.field(timings);
        }
    };

    // ---- observe (02a §3.3): sense at t_k, decide over (t_k, t_{k+1}]

    // The sample sequences [first, end) of one of the host's sensors in this step (02a §5.2)
    struct sensor_range
    {
        std::uint32_t sensor_id = 0;
        std::uint64_t first = 0;
        std::uint64_t end = 0; // first == end: no sample this step

        bool operator==(const sensor_range&) const = default;

        template<typename View>
        void serialize(View& view)
        {
            view.field(sensor_id);
            view.field(first);
            view.field(end);
        }
    };

    enum class contact_type : std::uint8_t
    {
        obstacle,
        kerb,
        actor,
        vehicle
    };

    constexpr enum_range<contact_type> enum_values(contact_type) noexcept
    {
        return { contact_type::obstacle, contact_type::vehicle };
    }

    // One of the vehicle's contacts in state k (05 §7)
    struct contact
    {
        entity_id other = no_entity; // no_entity for the world mesh
        contact_type type = contact_type::obstacle;
        float depth = 0.0f; // m
        Eigen::Vector3f point = Eigen::Vector3f::Zero(); // vehicle frame

        template<typename View>
        void serialize(View& view)
        {
            view.field(other);
            view.field(type);
            view.field(depth);
            view.field(point);
        }
    };

    struct observe_request
    {
        static constexpr message_type type = message_type::observe_request;

        std::uint64_t step_index = 0;
        std::int64_t simulation_time_ns = 0;
        std::vector<sensor_range> sensor_ranges; // every sensor of this host, so the host knows what to wait for
        std::vector<contact> contacts;
        bool on_drivable = true; // all four footprint corners on drivable ground (05 §7.2)

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(simulation_time_ns);
            view.field(sensor_ranges);
            view.field(contacts);
            view.field(on_drivable);
        }
    };

    struct observe_reply
    {
        static constexpr message_type type = message_type::observe_reply;

        std::uint64_t step_index = 0;
        phase_status status = phase_status::ok;
        std::string fault_message;
        std::uint64_t stream_first = 0; // the host's scene stream range of step k, already published (02 §7.3)
        std::uint64_t stream_end = 0;
        std::uint32_t request_count = 0;
        phase_timings timings;

        template<typename View>
        void serialize(View& view)
        {
            view.field(step_index);
            view.field(status);
            view.field(fault_message);
            view.field(stream_first);
            view.field(stream_end);
            view.field(request_count);
            view.field(timings);
        }
    };

    // ---- host_status (02a §3.4): every 500 ms while loading or in a phase, and once when it ends

    // The states of 02a §3.6, run's sub-states flattened
    enum class host_state : std::uint8_t
    {
        unbound,
        connected,
        loading,
        ready,
        advancing,
        advanced,
        observing,
        faulted
    };

    constexpr enum_range<host_state> enum_values(host_state) noexcept
    {
        return { host_state::unbound, host_state::faulted };
    }

    enum class host_phase : std::uint8_t
    {
        loading,
        advance,
        observe,
        publishing
    };

    constexpr enum_range<host_phase> enum_values(host_phase) noexcept
    {
        return { host_phase::loading, host_phase::publishing };
    }

    struct host_status
    {
        static constexpr message_type type = message_type::host_status;

        host_state state = host_state::unbound;
        std::uint64_t step_index = 0;
        host_phase phase = host_phase::loading; // the phase running, or the one that just ended
        std::uint32_t phase_elapsed_ms = 0;
        std::uint8_t debug_mode = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(state);
            view.field(step_index);
            view.field(phase);
            view.field(phase_elapsed_ms);
            view.field(debug_mode);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
