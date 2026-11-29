#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_VEHICLE_REPORT_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_VEHICLE_REPORT_H

// The check of a host's vehicle report (docs/design/02a-world-host-protocol.md §3.2, 05 §11): every number finite, a
// unit quaternion within 1e-6, simulation_time_ns == t_k, and a jump only with discontinuity. A pose change larger
// than |v| Δt plus max(0.5 m, 3 |v| Δt) without it is a jump, |v| the larger speed of the two reports (the norm of
// linear_velocity or |speed|). Step 0 returns the initial state given at load. A violation is a host_fault with
// the violation's text, never a correction. The host checks its model's report before it leaves the process (05a §5.1),
// and the World what arrives. Pure.

#include "avis/network/protocol/common_types.h"

#include <cstdint>
#include <optional>
#include <string>

namespace avis::network::protocol::world_host
{
    inline constexpr double unit_quaternion_tolerance = 1e-6;
    inline constexpr double minimum_jump_tolerance_m = 0.5;
    // How far step 0's pose may lie from the initial state given at load
    inline constexpr double initial_position_tolerance_m = 1e-3;
    inline constexpr double initial_orientation_tolerance_rad = 1e-3;

    struct report_expectation
    {
        std::uint64_t step_index = 0;
        std::int64_t simulation_time_ns = 0; // t_k
        std::int64_t delta_time_ns = 0;
        // Step k ≥ 1: the vehicle's state k−1; step 0: the initial state given at load
        protocol::vehicle_state previous;
    };

    // The violation, or nullopt for a valid report
    std::optional<std::string>
        check_vehicle_report(const protocol::vehicle_state& report, const report_expectation& expected);
} // namespace avis::network::protocol::world_host

#endif
