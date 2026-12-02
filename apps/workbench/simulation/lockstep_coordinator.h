#ifndef AVIS_WORKBENCH_SIMULATION_LOCKSTEP_COORDINATOR_H
#define AVIS_WORKBENCH_SIMULATION_LOCKSTEP_COORDINATOR_H

// The Workbench's side of the lockstep (docs/design/02-communication.md §5.5–§5.8, §7, §8, §8.1; docs/tasks/
// 12-workbench.md §12.19): one World and the scenario's hosts, through their endpoints (simulation_endpoint.h). It
// carries out tick_controller's send_load, send_step and send_unload, and reports what came of them as events, which
// the simulation thread hands back to tick_controller (12.21).
//
// - **Load order** (02 §7.2 rule 4): the World's load, then every host's in parallel with what the World's reply gives
//   it; load_finished once every host has answered. Every diagnostic joins its problems.
// - **One step in flight** (rule 1). It completes when the step result is in and, with a scene stream, every message
//   of its ranges (02 §7.3); step_completed then hands the result over, and the caller takes the messages.
// - **Inactivity, not duration** (rule 5): a load or step fails only after communication_timeout with nothing for it:
//   no reply, world_status, host_status, scene stream message or sample (note_activity). A World in debug mode never
//   times out (§8.1); the hosts' silence is the World's to judge. A query that reaches its backstop while things still
//   arrive is sent again: the World holds or answers it from its cache (§7.1).
// - **Failures** (§8) are step_failed events with a lockstep_failure. After a failure (step_failure_kind::failure)
//   the step's reply and messages are still taken: a step that completes late is reported as step_completed, so
//   *Retry* (tick_controller) has nothing left to send. A step() for the failed step is the retry: it's sent again
//   unless the late result has already come. After a fault, only a load or an unload leaves the run.
// - **Liveliness** (§8, A-16): a lost World or host faults the run (World lost, host_lost), or, in debug mode, is
//   shown as suspended and waited for. A peer that reappears after it was lost is `stale` until the next load.
//
// Threads: the coordinator belongs to the thread that made it (the simulation thread), and so do the scene stream and
// the endpoints' use. The report_* calls are any thread's (the endpoints' completions, lockstep_watches' Zenoh
// handlers): they queue and call `wake`. update() takes what's queued.

#include "simulation/scene_stream.h"
#include "simulation/simulation_endpoint.h"

#include "avis/error.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/world/control.h"
#include "avis/simulation/tick_controller.h"

#include <exec/async_scope.hpp>
#include <stdexec/execution.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::workbench::simulation
{
    // 02 §8's failures, as the banner names them (12.21)
    enum class lockstep_failure : std::uint8_t
    {
        world_silent, // nothing from the World for communication_timeout
        stream_incomplete, // the reply is in, messages are missing, and nothing for communication_timeout
        host_unresponsive, // the World's verdict on a host
        host_fault, // a model fault
        host_lost, // a host's session token went
        world_lost, // the World's liveliness went
        protocol_error, // a reply that can't be read, or that doesn't fit the request
        data_error,
        world_fault,
        request_failed, // the query itself failed: no queryable, an error reply
        load_failed // the World or a host refused the load
    };

    std::string_view to_string(lockstep_failure failure) noexcept;

    // Whether a retry can mend it (failure), or the run needs a new start (fault)
    avis::simulation::step_failure_kind kind_of(lockstep_failure failure) noexcept;

    // The status light of a process (12.21's simulation bar)
    enum class process_status : std::uint8_t
    {
        connected, // bound and idle, or done with what was asked
        loading,
        busy, // the request in flight has taken longer than long_step_notice; detail says on what
        waiting, // a host the World waits for; detail says on what
        unresponsive,
        faulted,
        disconnected, // its liveliness went
        suspended, // in debug mode, its liveliness went: probably a breakpoint (§8.1)
        stale // it came back after it was lost: reconnect and restart the scenario (A-16)
    };

    std::string_view to_string(process_status status) noexcept;

    struct process_state
    {
        std::string id; // the World's id, or the host's scenario id
        process_status status = process_status::connected;
        std::string detail; // "advance, 12 s", the fault's text
        bool debug_mode = false;
    };

    // The World and the scenario's hosts, in scenario order (host_index is the position)
    struct lockstep_peers
    {
        std::shared_ptr<world_endpoint> world; // not null
        bool world_debug_mode = false; // from its describe
        std::vector<std::shared_ptr<host_endpoint>> hosts;
        std::vector<bool> hosts_debug_mode; // from their describes; missing entries are false
    };

    // What a load sends. world.hosts[i] is hosts[i]'s entry, in scenario order: the coordinator sets host_index and
    // debug_mode. In each host's request it sets world_id, host_index, timestep_ns, step_count and what the World's
    // reply gives (run_frame, vehicle_entity, initial_state); the rest is the scenario's.
    struct run_request
    {
        network::protocol::world::load_request world;
        std::vector<network::protocol::host::load_request> hosts;
    };

    struct load_problem
    {
        std::string process; // the World's id or the host's
        network::protocol::diagnostic diagnostic;
    };

    // ---- Events

    struct load_finished
    {
        bool ok = false;
        std::uint64_t step_count = 0;
        std::optional<lockstep_failure> failure; // when not ok
        std::string message; // when not ok: what failed, with its process
        std::vector<load_problem> problems; // every diagnostic, also when ok
        std::optional<network::protocol::world::load_reply> world; // the World's reply, when there was one
        std::vector<std::optional<network::protocol::host::load_reply>> hosts; // in scenario order
    };

    struct step_completed
    {
        network::protocol::world::step_result result; // status ok or end_of_data
        bool late = false; // after a failure: tick_controller takes it as the failed step's late commit
    };

    struct step_failed
    {
        std::optional<std::uint64_t> step; // none: no step in flight (a peer lost between steps)
        lockstep_failure failure = lockstep_failure::world_silent;
        std::string process; // the World's id or the host's; empty when it isn't one's
        std::string message;
    };

    struct unload_finished
    {
        std::vector<std::string> problems; // the World's or a host's failure to unload
    };

    using lockstep_event = std::variant<load_finished, step_completed, step_failed, unload_finished>;

    struct lockstep_options
    {
        std::chrono::milliseconds communication_timeout{ 5000 }; // workbench.yaml → lockstep (02 §7.2 rule 5)
        std::chrono::milliseconds long_step_notice{ 2000 };
        std::function<void()> wake; // any thread: something was queued for update()
    };

    class lockstep_coordinator
    {
    public:
        using clock = std::chrono::steady_clock;

        // `stream`, when there is one, outlives the coordinator; without one a step completes with its reply
        lockstep_coordinator(lockstep_peers peers, scene_stream* stream, lockstep_options options = {});
        // Stops what's in flight and waits for it
        ~lockstep_coordinator();

        lockstep_coordinator(const lockstep_coordinator&) = delete;
        lockstep_coordinator& operator=(const lockstep_coordinator&) = delete;

        // ---- The owning thread

        // Loads the run, or restarts it at step 0 (reload): whatever was in flight is forgotten. hosts must match the
        // peers' hosts (invalid_value otherwise, and nothing is sent).
        result<void> load(run_request request, clock::time_point now);

        // Sends step k. One step at a time, after the load: another is a logic error, and nothing is sent. The failed
        // step again is the retry (see above).
        result<void> step(const network::protocol::world::step_request& request, clock::time_point now);

        // Unloads the World and every host; what's in flight is forgotten. unload_finished follows.
        void unload(clock::time_point now);

        // Takes what has arrived, checks the step's stream and the timers, and returns what happened
        std::vector<lockstep_event> update(clock::time_point now);

        // When update() must run again for a timer; nullopt: only when woken
        std::optional<clock::time_point> next_due() const;

        // The World first, then the hosts in scenario order
        std::vector<process_state> statuses(clock::time_point now) const;

        // "Waiting for host-a: advance, 12 s" once the load or step has taken longer than long_step_notice; empty
        // otherwise
        std::string long_step_text(clock::time_point now) const;

        bool loaded() const noexcept;
        std::optional<std::uint64_t> step_in_flight() const noexcept;

        // ---- Any thread

        void report_world_status(const network::protocol::world_status& status);
        void report_host_status(std::size_t host); // a host_status heartbeat
        void report_world_liveliness(bool alive);
        void report_host_liveliness(std::size_t host, bool alive);
        void note_activity(); // a sample of the step (12.20)

    private:
        struct world_load_outcome
        {
            std::uint64_t generation = 0;
            result<network::protocol::world::load_reply> reply;
        };

        struct host_load_outcome
        {
            std::uint64_t generation = 0;
            std::size_t host = 0;
            result<network::protocol::host::load_reply> reply;
        };

        struct step_outcome
        {
            std::uint64_t generation = 0;
            std::uint64_t attempt = 0;
            result<network::protocol::world::step_result> reply;
        };

        struct unload_outcome
        {
            std::uint64_t generation = 0;
            std::string process;
            result<void> reply;
        };

        struct liveliness_change
        {
            std::optional<std::size_t> host; // none: the World
            bool alive = true;
        };

        using arrival =
            std::variant<world_load_outcome, host_load_outcome, step_outcome, unload_outcome, liveliness_change>;

        enum class run_phase : std::uint8_t
        {
            idle,
            loading_world,
            loading_hosts,
            ready, // loaded, no step in flight
            stepping,
            faulted, // a fault: only load or unload leave it
            unloading
        };

        struct flight
        {
            network::protocol::world::step_request request;
            std::uint64_t attempt = 0; // the query whose reply counts; a resend's is newer
            std::optional<network::protocol::world::step_result> reply; // ok or end_of_data
            clock::time_point reply_at{};
            std::optional<lockstep_failure> failed; // reported; a late completion is reported as such
        };

        struct peer_state
        {
            std::string id;
            bool debug_mode = false;
            bool alive = true;
            bool lost = false; // lost in this run: back again reads stale
            std::optional<process_status> problem; // unresponsive, faulted
            std::string problem_detail;
        };

        // Starts a request; its outcome, made by wrap from result<Reply>, is posted
        template<typename Reply, typename Wrap>
        void start(any_sender_of<Reply> sender, Wrap wrap);

        void post(arrival item);
        void handle(arrival item, clock::time_point now, std::vector<lockstep_event>& events);
        void handle_world_load(world_load_outcome outcome, clock::time_point now, std::vector<lockstep_event>& events);
        void handle_host_load(host_load_outcome outcome, std::vector<lockstep_event>& events);
        void handle_step(step_outcome outcome, clock::time_point now, std::vector<lockstep_event>& events);
        void handle_liveliness(liveliness_change change, std::vector<lockstep_event>& events);
        void check_flight(clock::time_point now, std::vector<lockstep_event>& events);
        void check_silence(clock::time_point now, std::vector<lockstep_event>& events);

        void send_step(clock::time_point now);
        void finish_load(std::vector<lockstep_event>& events);
        void fail_load(lockstep_failure failure, std::string message, std::vector<lockstep_event>& events);
        void fail_step(
            lockstep_failure failure, std::string process, std::string message, std::vector<lockstep_event>& events);
        void restart(clock::time_point now); // forgets what's in flight
        void activity(clock::time_point now);

        clock::time_point last_activity() const;
        bool world_waited_for() const noexcept; // in a load or a step
        peer_state* host_by_id(std::string_view id);

        lockstep_peers peers_;
        scene_stream* stream_;
        lockstep_options options_;

        peer_state world_;
        std::vector<peer_state> hosts_;

        run_phase phase_ = run_phase::idle;
        std::uint64_t generation_ = 0; // a load or unload starts another: arrivals of an earlier one are dropped
        std::uint64_t attempts_ = 0;
        clock::time_point request_sent_{}; // the load or the step's first send
        clock::time_point activity_{}; // the last arrival for the request in flight, on this thread
        std::optional<run_request> run_;
        std::optional<network::protocol::world::load_reply> world_reply_;
        std::vector<std::optional<network::protocol::host::load_reply>> host_replies_;
        std::size_t host_loads_pending_ = 0;
        std::uint64_t step_count_ = 0;
        std::optional<flight> flight_;
        std::size_t unloads_pending_ = 0;
        std::vector<std::string> unload_problems_;

        mutable std::mutex mutex_;
        std::vector<arrival> arrived_;
        std::optional<network::protocol::world_status> world_status_; // the last one
        clock::time_point status_activity_{}; // when a world_status, host_status or sample last came

        exec::async_scope scope_; // last: its work reports to the rest
    };
} // namespace avis::workbench::simulation

#endif
