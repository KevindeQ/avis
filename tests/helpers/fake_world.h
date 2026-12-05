#ifndef AVIS_TESTS_HELPERS_FAKE_WORLD_H
#define AVIS_TESTS_HELPERS_FAKE_WORLD_H

// A scriptable World on a session (docs/tasks/13-network.md §13.13): the counterpart the Workbench's coordinator
// (task 12) and the Driver Host's service (task 20) are tested against. It isn't the World: it implements the binding,
// 02 §7.1's state table (deferred and held requests, the cached retry, out_of_order), the two-phase step with hosts
// (02a §3), host registration and subscriptions, the inactivity rule over host_status, world_status heartbeats, and
// per-step scripts for what it publishes. Everything else (sensors, actors, tiles) is what the scripts say.
//
// Threads: the Zenoh handlers post to a service thread, which owns the state; a load or a step runs on an executor
// thread, and requests that arrive meanwhile are deferred or held as 02 §7.1 says. The accessors may be called from
// any thread.

#include "helpers/fake_support.h"

#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/protocol/world_host/capture.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/network/session.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace avis::tests
{
    // A lidar sample the World publishes on a host's sensor key in the sensors phase. The World fills the header's
    // sensor id, kind, step and capture time.
    struct scripted_sample
    {
        std::string host_id;
        std::uint32_t sensor_id = 0;
        network::protocol::world_host::lidar_points points;
    };

    // What the World does in one step. Phases run in order: actors (compute_delay), advance, sensors (samples),
    // observe (and the simulated hosts' streams), publishing (messages).
    struct world_step_script
    {
        std::vector<world_stream_message> messages; // the World's scene stream for the step
        std::map<std::string, std::vector<host_stream_message>> simulated_host_messages; // per simulated host
        std::vector<scripted_sample> samples;

        std::chrono::milliseconds compute_delay{ 0 }; // in the actors phase
        std::optional<std::string> waiting_for; // a host world_status names in waiting_for during compute_delay
        bool heartbeats = true; // false: silent during compute_delay

        bool publish_after_reply = false; // the World stream after the step_result instead of before
        std::chrono::milliseconds trickle{ 0 }; // between two published messages
        std::optional<std::size_t> drop_message; // an index of messages left out the first time (a retry sends it)

        // A fault the step ends with: host_fault, host_unresponsive, data_error or world_fault, with its host and text
        std::optional<network::protocol::world::step_status> fault;
        std::string fault_host_id;
        std::string fault_message;
    };

    struct fake_world_options
    {
        std::string world_id = "world-0";

        // The describe reply; the fake sets world_id, the protocol versions and the binding
        network::protocol::world::describe_reply catalogue;

        std::uint64_t step_count = 10; // the load reply's; step_count − 1 ends with end_of_data
        std::chrono::milliseconds load_delay{ 0 };
        std::optional<network::protocol::world::load_status> load_failure; // the load's status instead of ok

        std::chrono::milliseconds heartbeat_interval{ 500 };
        // A host is unresponsive after this long with no reply and no host_status (02 §7.2 rule 5); never in debug mode
        std::chrono::milliseconds host_timeout{ 5000 };
        std::chrono::milliseconds phase_backstop{ 60000 }; // the advance and observe queries' own timeout

        // Hosts of the load that the World treats as registered and subscribed: no process behind them, their streams
        // come from the scripts (simulated_host_messages)
        std::vector<std::string> simulated_hosts;

        // Refusals of the registration (02a §3.1): register_vehicle's status, and subscribe's with its diagnostics
        std::optional<network::protocol::world_host::register_status> register_refusal;
        std::vector<network::protocol::diagnostic> register_diagnostics; // in every register_vehicle reply
        std::optional<std::vector<network::protocol::diagnostic>> subscribe_refusal;
        bool answer_subscribe = true; // false: subscribe is never answered

        // Files named by their hash (16 lowercase hex characters), served on the asset keys (02 §5.10)
        std::filesystem::path asset_directory;

        // Answers to the hosts' requests (02a §6, §7), on the service thread. Without one: a description with the
        // World's id, flat drivable ground under every point, no tiles, an unknown route, no objects. A privileged
        // request that the host's registration switched off is refused before.
        std::function<network::protocol::world_host::world_info_reply()> world_info;
        std::function<network::protocol::world_host::ground_reply(const network::protocol::world_host::ground_request&)>
            ground;
        std::function<network::protocol::world_host::route_reply(const network::protocol::world_host::route_request&)>
            route;
        std::function<network::protocol::world_host::world_geometry_reply(
            const network::protocol::world_host::world_geometry_request&)>
            world_geometry;
        std::function<network::protocol::world_host::ideal_objects_reply(
            const network::protocol::world_host::ideal_objects_request&)>
            ideal_objects;
        std::map<std::string, network::protocol::world_host::tile_payload> tiles; // by key; another is an error reply

        // The capture (02a §9): a lidar capture's points, served on its sample key, and the recorded frame's, offered
        // when the request asks for it. Without capture_points every capture is refused. The World fills the header's
        // model, step (the last committed) and sensor pose (the request's).
        std::optional<network::protocol::world_host::lidar_points> capture_points;
        std::optional<network::protocol::world_host::lidar_points> recorded_points;

        bool sensor_shared_memory = false; // sensor publishers with shared_memory (02 §2.1)
    };

    // A World request a host made, as the World received it
    struct world_request_record
    {
        network::keys::world_method method = network::keys::world_method::ground;
        network::protocol::world_host::request_prefix prefix;
    };

    class fake_world
    {
    public:
        fake_world(network::session& session, fake_world_options options);
        ~fake_world();

        fake_world(const fake_world&) = delete;
        fake_world& operator=(const fake_world&) = delete;

        // The script of step k; steps without one use the default script, or nothing
        void script_step(std::uint64_t step, world_step_script script);
        void set_default_script(std::function<world_step_script(std::uint64_t step)> script);

        network::protocol::world_state state() const;
        std::string bound_session() const; // empty when unbound
        // How often step k has executed since the last load (a held or cached retry doesn't count)
        int executions(std::uint64_t step) const;
        int loads() const;
        int describes() const; // describe queries answered
        std::vector<world_request_record> requests() const; // world services and privileged requests
        std::vector<std::string> tile_fetches() const; // the keys, in arrival order
        std::vector<network::protocol::world_host::capture_request> captures() const; // in arrival order
        std::vector<std::string> capture_fetches() const; // the payload keys asked for, in arrival order
        // "register_vehicle host-a", "subscribe host-a", in arrival order
        std::vector<std::string> registration_requests() const;
        std::optional<network::protocol::world_host::register_vehicle_request> last_registration() const;
        std::optional<network::protocol::world_host::subscribe_request> last_subscription() const;
        // The sensor keys of a host's subscriptions, by sensor id
        std::vector<std::string> sensor_keys(const std::string& host_id) const;

    private:
        struct impl;
        std::unique_ptr<impl> impl_;
    };
} // namespace avis::tests

#endif
