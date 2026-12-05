#ifndef AVIS_WORKBENCH_SIMULATION_SCENE_STREAM_H
#define AVIS_WORKBENCH_SIMULATION_SCENE_STREAM_H

// The scene streams of the World and the bound hosts (docs/design/02-communication.md §6, §7.3; docs/tasks/
// 12-workbench.md §12.17): staged per source by stream sequence until a step's ranges are complete, then taken in the
// order of the step result's sources[]. scene_applier writes what's taken to the scene.
//
// - A message whose sequence was taken already is dropped. One with a sequence that's staged replaces it: a retry's
//   duplicate is the same message, and a late one of the run before gives way to this run's.
// - A message inside a step's range that belongs to another step is a leftover of the run before: it's dropped and its
//   sequence counts as missing.
// - A message that can't be read isn't staged: check() reports it when the step misses it. A retry publishes it again.
// - The World's ideal_objects records come on their own keys but use its stream sequence (02 §7.3), so they're staged
//   with its messages.
//
// Threads: receive() is any thread's (Zenoh's: it reads the header, copies the frame and queues it). Everything else is
// the simulation thread's, which decodes.

#include "avis/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::workbench::simulation
{
    // The channels of both kinds of source (02 §3); a host has no vehicle, tiles and objects
    enum class stream_channel : std::uint8_t
    {
        entity,
        tiles,
        transform,
        vehicle,
        properties,
        geometry,
        event,
        objects
    };

    // In stream_channel's order
    using scene_message = std::variant<
        network::protocol::entity_update,
        network::protocol::world_tiles,
        network::protocol::transform_update,
        network::protocol::vehicle_state_update,
        network::protocol::entity_properties,
        network::protocol::geometry_update,
        network::protocol::timeline_event,
        network::protocol::world_host::ideal_objects_record>;

    // A message of a committed step
    struct stream_message
    {
        std::size_t source = 0; // 0: the World; i + 1: host i
        std::uint64_t sequence = 0;
        std::size_t objects_of = 0; // objects: the host it's about
        scene_message message;
        std::uint64_t frame_hash = 0; // the XXH3-64 of the frame it came in, for the stepper's hashes (13 §6)
        std::size_t frame_size = 0; // the frame's bytes, header included, for the stepper's timings (task 21.5)
    };

    // What else holds a step's commit: the lidar samples the 3D view shows (12.20)
    class commit_condition
    {
    public:
        virtual ~commit_condition() = default;

        virtual bool complete(const network::protocol::world::step_result& result) = 0;

        // When something it waits for last arrived: the wait for what's missing restarts then too. The epoch before
        // the first.
        virtual std::chrono::steady_clock::time_point last_arrival() const noexcept
        {
            return {};
        }

        // What it waits for, for the banner and the log
        virtual std::string describe_missing(const network::protocol::world::step_result&)
        {
            return "a sample the 3D view shows";
        }
    };

    enum class commit_state : std::uint8_t
    {
        waiting,
        complete,
        incomplete // nothing has arrived for the communication timeout: stream_incomplete (02 §8)
    };

    struct scene_stream_options
    {
        std::chrono::milliseconds communication_timeout = std::chrono::seconds{ 5 }; // workbench.yaml's lockstep
        std::function<void()> arrived; // after each message, on the thread that received it: the coordinator's activity
        commit_condition* condition = nullptr; // outlives the stream
    };

    class scene_stream
    {
    public:
        using clock = std::chrono::steady_clock;

        // Subscribes to the World's channels and the objects keys, and each host's channels. The session outlives it.
        // invalid_key_expression for ids that make no key, and the session's declaration errors.
        static result<std::unique_ptr<scene_stream>> subscribe(
            network::session& session,
            std::string_view session_id,
            std::string_view world_id,
            std::span<const std::string> host_ids,
            scene_stream_options options = {});

        // Without subscribers: whoever has the messages calls receive()
        explicit scene_stream(std::vector<std::string> host_ids, scene_stream_options options = {});

        scene_stream(const scene_stream&) = delete;
        scene_stream& operator=(const scene_stream&) = delete;

        // Any thread. A source or host that isn't one is a logic error, ignored with a debug check.
        void receive(
            std::size_t source, stream_channel channel, std::span<const std::byte> frame, std::size_t objects_of = 0);

        // Every source starts again at sequence 0 (a World's load, 02 §7.3); what has arrived is dropped
        void begin_run();

        // The same for one host (its load, 02 §5.8)
        void restart_host(std::size_t host);

        // Whether step result's messages are all in, the condition's included. `reply_at`: when the result came, since
        // the wait for what's missing starts then at the earliest. Fails with protocol_error_kind::invalid_value for
        // ranges that can't be (the World isn't first, an unknown or repeated source, not from the next sequence on),
        // and, once each, for a message of the step that couldn't be read.
        result<commit_state> check(
            const network::protocol::world::step_result& result, clock::time_point reply_at, clock::time_point now);

        // The step's messages: source by source in the order of sources[], each in sequence order. They're gone from
        // here, and what's staged before them too. Fails like check, and with protocol_error_kind::invalid_value when
        // the step isn't complete.
        result<std::vector<stream_message>> take(const network::protocol::world::step_result& result);

        // The first message check() waits for, for the banner and the log; empty when none is missing
        std::string describe_missing(const network::protocol::world::step_result& result);

        // When a message last arrived; the epoch before the first
        clock::time_point last_arrival() const noexcept
        {
            return clock::time_point{ clock::duration{ last_arrival_.load(std::memory_order_acquire) } };
        }

        std::size_t host_count() const noexcept
        {
            return sources_.size() - 1;
        }

        // "world" or the host's id
        std::string_view source_name(std::size_t source) const noexcept;

    private:
        struct arrived_frame
        {
            std::size_t source = 0;
            stream_channel channel = stream_channel::entity;
            std::size_t objects_of = 0;
            std::uint64_t sequence = 0;
            network::message_buffer frame;
        };

        struct staged_message
        {
            std::size_t objects_of = 0;
            scene_message message;
            std::uint64_t frame_hash = 0;
            std::size_t frame_size = 0;
        };

        struct source_state
        {
            std::string id; // empty: the World
            std::uint64_t next = 0; // the first sequence not taken yet
            std::map<std::uint64_t, staged_message> staged; // by sequence
            std::uint64_t run = 0; // guarded by mutex_: what was received in an earlier one is dropped
        };

        // A message that couldn't be read
        struct damage
        {
            std::size_t source = 0;
            std::optional<std::uint64_t> sequence; // none: its header couldn't be either
            std::string message;
        };

        struct missing_message
        {
            std::size_t source = 0;
            std::uint64_t sequence = 0;
        };

        // Decodes and stages what has arrived
        void drain();

        // The sources' positions, in the order of sources[]
        result<std::vector<std::size_t>> validate(const network::protocol::world::step_result& result) const;

        // The first sequence that isn't staged, or only with a leftover, which is dropped
        std::optional<missing_message>
            first_missing(const network::protocol::world::step_result& result, std::span<const std::size_t> order);

        scene_stream_options options_;
        std::vector<source_state> sources_; // the World, then the hosts
        std::vector<damage> damage_; // not replaced by a retry yet

        std::mutex mutex_;
        std::vector<arrived_frame> arrived_;

        std::atomic<clock::duration::rep> last_arrival_{ 0 };

        std::vector<network::subscriber> subscribers_; // last: their handlers use the rest
    };
} // namespace avis::workbench::simulation

#endif
