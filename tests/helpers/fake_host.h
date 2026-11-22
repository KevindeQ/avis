#ifndef AVIS_TESTS_HELPERS_FAKE_HOST_H
#define AVIS_TESTS_HELPERS_FAKE_HOST_H

// A scriptable host on a session (docs/tasks/13-network.md §13.13): the counterpart the World's host coordinator
// (task 19) is tested against, and the host side of the loopback tests. It isn't the Driver Host: toward the Workbench
// it answers describe, connect (as_host_id), load, unload and layers and sends host_status; toward the World it
// registers and subscribes during its load and answers advance and observe with 02a §3.5's caches (a repeated phase
// returns the cached reply and re-publishes, a phase in progress is held). Each step's phases follow a script: stream
// messages, World requests, faults, silence.
//
// Threads: as the fake World (fake_world.h): a service thread owns the state, a load or a phase runs on an executor.

#include "helpers/fake_support.h"

#include "avis/network/message_buffer.h"
#include "avis/network/protocol/connection.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/network/session.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace avis::tests
{
    // What the host does in one phase of a step
    struct host_phase_script
    {
        std::vector<host_stream_message> messages; // observe only: the host's stream, published before the reply
        std::uint32_t ground_requests = 0; // World requests made in the phase, with consecutive request indices
        std::uint32_t ideal_objects_requests = 0;
        std::optional<std::string> fault; // host_fault with this message
        std::chrono::milliseconds delay{ 0 }; // the model's compute time
        bool heartbeats = true; // false: silent during delay
    };

    struct host_step_script
    {
        host_phase_script advance;
        host_phase_script observe;
    };

    struct fake_host_options
    {
        std::string host_id = "host-0"; // the process's own id, for discovery

        // The describe reply; the fake sets host_id, the versions, the binding and debug_mode
        network::protocol::host::describe_reply catalogue;
        network::protocol::debug_mode_info debug_mode;

        std::chrono::milliseconds heartbeat_interval{ 500 };
        std::chrono::milliseconds world_timeout{ 10000 }; // register_vehicle, subscribe and World requests

        // Subscribed during the load (02a §4.5)
        std::vector<network::protocol::world_host::sensor_subscription> sensors;
        network::protocol::world_host::privileged_switches privileged;

        // How long observe waits for its samples before it faults
        std::chrono::milliseconds sample_timeout{ 10000 };
    };

    // A World request's reply as the host got it
    struct host_request_record
    {
        std::uint64_t step = 0;
        std::uint32_t request_index = 0;
        bool ground = true; // false: ideal_objects
        network::protocol::world_host::request_status status = network::protocol::world_host::request_status::ok;
    };

    class fake_host
    {
    public:
        fake_host(network::session& session, fake_host_options options);
        ~fake_host();

        fake_host(const fake_host&) = delete;
        fake_host& operator=(const fake_host&) = delete;

        void script_step(std::uint64_t step, host_step_script script);

        network::protocol::world_host::host_state state() const;
        std::string bound_session() const; // empty when unbound
        std::string session_host_id() const; // as_host_id while bound
        // How often a phase of step k has run the model since the last load (cached and held answers don't count)
        int executions(std::uint64_t step, network::protocol::world_host::host_phase phase) const;
        int loads() const;
        // The samples received on a sensor key since the last load, by sequence
        std::map<std::uint64_t, network::message_buffer> samples(std::uint32_t sensor_id) const;
        std::vector<host_request_record> requests() const;
        std::vector<std::string> enabled_layers() const;

    private:
        struct impl;
        std::unique_ptr<impl> impl_;
    };
} // namespace avis::tests

#endif
