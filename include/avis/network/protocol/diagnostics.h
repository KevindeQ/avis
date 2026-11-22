#ifndef AVIS_NETWORK_PROTOCOL_DIAGNOSTICS_H
#define AVIS_NETWORK_PROTOCOL_DIAGNOSTICS_H

// Diagnostics (docs/design/02-communication.md §5.11, §5.12; docs/tasks/13-network.md §13.10): the World's heartbeat,
// log records and telemetry. Pub/sub, best effort; they never affect determinism.

#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace avis::network::protocol
{
    // ---- world_status (02 §5.11): every 500 ms while a load or a step is in progress, and once when it ends

    // The World's state (02 §7.1)
    enum class world_state : std::uint8_t
    {
        unbound,
        connected,
        loading,
        waiting_for_hosts,
        ready,
        stepping,
        faulted,
        ended
    };

    constexpr enum_range<world_state> enum_values(world_state) noexcept
    {
        return { world_state::unbound, world_state::ended };
    }

    enum class world_phase : std::uint8_t
    {
        loading,
        actors,
        advance,
        compose,
        contacts,
        sensors,
        observe,
        publishing
    };

    constexpr enum_range<world_phase> enum_values(world_phase) noexcept
    {
        return { world_phase::loading, world_phase::publishing };
    }

    // What the World waits for a host to finish
    enum class host_wait_phase : std::uint8_t
    {
        registering,
        advance,
        observe
    };

    constexpr enum_range<host_wait_phase> enum_values(host_wait_phase) noexcept
    {
        return { host_wait_phase::registering, host_wait_phase::observe };
    }

    struct waiting_host
    {
        std::string host_id;
        host_wait_phase phase = host_wait_phase::advance;
        std::uint32_t last_heartbeat_age_ms = 0;
        std::uint8_t debug_mode = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(phase);
            view.field(last_heartbeat_age_ms);
            view.field(debug_mode);
        }
    };

    struct world_status
    {
        static constexpr message_type type = message_type::world_status;

        world_state state = world_state::unbound;
        std::uint64_t step_index = 0; // the step in progress; 0 during a load
        world_phase phase = world_phase::loading;
        std::uint32_t phase_elapsed_ms = 0;
        std::vector<waiting_host> waiting_for; // the hosts the World is waiting for
        std::uint32_t stream_published = 0; // this step's scene stream messages so far
        std::uint64_t bytes_published = 0; // and their bytes

        template<typename View>
        void serialize(View& view)
        {
            view.field(state);
            view.field(step_index);
            view.field(phase);
            view.field(phase_elapsed_ms);
            view.field(waiting_for);
            view.field(stream_published);
            view.field(bytes_published);
        }
    };

    // ---- log_record (02 §5.12)

    // The levels of avis::log_level without off, in the same order
    enum class log_level : std::uint8_t
    {
        trace,
        debug,
        info,
        warn,
        error,
        critical
    };

    constexpr enum_range<log_level> enum_values(log_level) noexcept
    {
        return { log_level::trace, log_level::critical };
    }

    // step_index of a record outside any step
    inline constexpr std::uint64_t no_step = std::numeric_limits<std::uint64_t>::max();

    struct log_record
    {
        static constexpr message_type type = message_type::log_record;

        std::int64_t timestamp_ns = 0; // wall clock
        log_level level = log_level::info;
        std::string logger;
        std::string message;
        std::uint64_t step_index = no_step;

        bool has_step() const noexcept
        {
            return step_index != no_step;
        }

        template<typename View>
        void serialize(View& view)
        {
            view.field(timestamp_ns);
            view.field(level);
            view.field(logger);
            view.field(message);
            view.field(step_index);
        }
    };

    // ---- telemetry (02 §5.12): tile residency and prefetch, GPU memory, per-model memory, cumulative timings. No
    // scene or sensor data.

    struct telemetry_counter
    {
        std::string name; // dotted, such as tiles.resident
        double value = 0.0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(value);
        }
    };

    struct telemetry
    {
        static constexpr message_type type = message_type::telemetry;

        std::int64_t timestamp_ns = 0; // wall clock
        std::vector<telemetry_counter> counters;

        template<typename View>
        void serialize(View& view)
        {
            view.field(timestamp_ns);
            view.field(counters);
        }
    };
} // namespace avis::network::protocol

#endif
