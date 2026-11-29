#ifndef AVIS_SIMULATION_RUN_FILES_PROTOCOL_H
#define AVIS_SIMULATION_RUN_FILES_PROTOCOL_H

// The mapping between run files and the protocol (docs/design/02-communication.md §5.2–§5.8): the World's and the
// hosts' load requests built from a run, the catalogue views (catalogue.h) built from the describe replies, and
// diagnostics in both directions, so the World's and the hosts' join the problems list with their paths.
//
// The only header of the simulation component that includes avis/network/protocol/ (checked by tests/CMakeLists.txt).

#include "avis/error.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/simulation/catalogue.h"
#include "avis/simulation/diagnostic.h"
#include "avis/simulation/load_result.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace avis::simulation
{
    // The World's load (02 §5.5): the scenario's name, the world setup's text, the timestep, the seed, the duration
    // (absent for `recorded`), the sun override when visualization.environment.sun isn't `world` (04 §2.2), and the
    // hosts in scenario order with their index, spawn, route, visibility group and debug mode. debug_modes[i] is the
    // debug mode of the host bound to the scenario's hosts[i], from its describe (0 past the end). Nothing else of
    // `visualization` is sent.
    //
    // Fails with invalid_configuration when the scenario or the world setup didn't parse, or there are more than 256
    // hosts. Validation (15.5, 15.8) is the caller's: a run with errors maps as it is.
    result<network::protocol::world::load_request>
        to_world_load_request(const run_files& run, std::span<const std::uint8_t> debug_modes = {});

    // Host i's load (02 §5.8): the host setup's text, the mesh bytes, the bound World's id (world_id, the process's
    // id from its describe, not the setup's world), the host index, host_seed (14.7), the timestep, and from the
    // World's reply the step count, run frame, vehicle entity and initial state; the scenario's route and the debug
    // layers visualization.layers turns on for the host.
    //
    // Fails with invalid_configuration when the scenario or the host setup didn't parse, a mesh wasn't read, the index
    // is out of range, or the reply has no entry for the host.
    result<network::protocol::host::load_request> to_host_load_request(
        const run_files& run,
        std::size_t host_index,
        const network::protocol::world::load_reply& reply,
        std::string_view world_id);

    struct sensor_mapping
    {
        std::vector<network::protocol::world_host::sensor_subscription> sensors; // in the setup's order
        std::vector<diagnostic> diagnostics;
    };

    // A host setup's sensors as the subscriptions its host makes (02a §4.5): the mount's roll, pitch and yaw as a
    // quaternion (Rz(yaw) · Ry(pitch) · Rx(roll)), and the kind parameters' names and calibration as the protocol's.
    // An unknown name and a calibration that can't be read are errors, an unknown key of a calibration is a warning;
    // paths are <role>.sensors[i].kind_parameters.<key>. The rest is validate_host_setup's and the World's to check.
    sensor_mapping to_sensor_subscriptions(std::span<const sensor_entry> sensors, std::string_view role = "host");

    // The catalogue views (15.8), parsing each schema with 15.7. A schema that doesn't parse becomes schema_error; an
    // empty one is an empty schema (a model without parameters). A manifest hash that isn't 16 hex digits is left
    // absent, and frame_count is absent: world_entry has none.
    world_catalogue to_world_catalogue(const network::protocol::world::describe_reply& reply);
    host_catalogue to_host_catalogue(const network::protocol::host::describe_reply& reply);

    // A diagnostic without its location, and back. The protocol's info is a warning here, since the problems list has
    // no info level; errors and warnings round-trip.
    diagnostic from_protocol(const network::protocol::diagnostic& d);
    network::protocol::diagnostic to_protocol(const diagnostic& d);

    // The World's load diagnostics, located in the run: a path under `world` in the world setup, one under a host id
    // in that host's setup, any other in the scenario
    std::vector<diagnostic>
        from_world_diagnostics(std::span<const network::protocol::diagnostic> diagnostics, const run_files& run);

    // Host i's load diagnostics. A host names itself `host` (host.model.parameters.target_speed); that first part
    // becomes the scenario's id for it, and the diagnostic is located in its setup.
    std::vector<diagnostic> from_host_diagnostics(
        std::span<const network::protocol::diagnostic> diagnostics, const run_files& run, std::size_t host_index);
} // namespace avis::simulation

#endif
