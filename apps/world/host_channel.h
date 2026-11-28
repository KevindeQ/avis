#ifndef AVIS_WORLD_HOST_CHANNEL_H
#define AVIS_WORLD_HOST_CHANNEL_H

// The World's line to one host for the lockstep (docs/design/05-world.md §2.2, 02a §3, 02 §7.2 rule 5, §8, §8.1): the
// interface the host coordinator owns, implemented by zenoh_host_channel and, in tests, fake_host_channel. Retries
// and timeouts live behind it: a phase completes with the host's reply, or with the host unresponsive (silent for
// host_communication_timeout), lost (its session token gone) or failed (no usable reply).
//
// A phase completes through a callback rather than a sender: a virtual function can't return the unnamed sender of
// a pipeline, and the codebase keeps type erasure out (D-66, 07 §4.1), so the polymorphism sits above the sender.
//
// Threads: the coordinator starts at most one phase at a time per channel. A completion may run on any thread (a
// Zenoh or IO thread, a timer), exactly once per advance, observe or retry_pending call. status() may be called from
// any thread.

#include "avis/network/protocol/world_host/lockstep.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>

namespace avis::world
{
    enum class phase_outcome_kind : std::uint8_t
    {
        replied, // the host's reply, whatever its status
        unresponsive, // silent for host_communication_timeout (never in debug mode); retry_pending re-sends
        lost, // the host's session token disappeared (never in debug mode); a restart is needed
        failed // no usable reply: it didn't decode, or the query failed; message says why
    };

    std::string_view to_string(phase_outcome_kind kind) noexcept;

    struct phase_outcome
    {
        phase_outcome_kind kind = phase_outcome_kind::replied;
        // The reply when kind is replied: an advance_reply for advance, an observe_reply for observe
        std::variant<
            std::monostate,
            network::protocol::world_host::advance_reply,
            network::protocol::world_host::observe_reply>
            reply;
        std::string message; // why, when not replied
    };

    using phase_completion = std::move_only_function<void(phase_outcome)>;

    // What the World knows of a host's liveness, for world_status.waiting_for (02 §5.11)
    struct host_channel_status
    {
        // Since the last sign of life: a host_status, a phase reply or a stream message; nullopt before the first
        std::optional<std::chrono::milliseconds> silence;
        std::optional<network::protocol::world_host::host_status> last_status;
        bool debug_mode = false; // from the load request, or the host's host_status
        bool suspended = false; // in debug mode with its token gone: "suspended?" (02 §8.1)
        bool lost = false; // its token gone outside debug mode
    };

    class host_channel
    {
    public:
        virtual ~host_channel() = default;

        // Phase 1 and phase 2 of step k (02a §3.2, §3.3). A new phase replaces a pending one.
        virtual void advance(network::protocol::world_host::advance_request request, phase_completion done) = 0;
        virtual void observe(network::protocol::world_host::observe_request request, phase_completion done) = 0;

        // After an unresponsive completion: the pending phase again, re-sent (the host answers a repeat with its
        // cached or held result, 02a §3.5), or its late reply if it came meanwhile. Without a pending phase it
        // completes with failed.
        virtual void retry_pending(phase_completion done) = 0;

        virtual host_channel_status status() const = 0;
    };

    // The inactivity rule (02 §7.2 rule 5, §8.1), on a clock the caller gives: every sign of life restarts the timer,
    // and silence for the timeout is a time-out, except in debug mode, which never times out. Not thread-safe: its
    // owner locks.
    class host_activity
    {
    public:
        using clock = std::chrono::steady_clock;

        explicit host_activity(clock::duration timeout, bool debug_mode = false) noexcept :
            timeout_{ timeout },
            debug_mode_{ debug_mode }
        {}

        // A host_status, a phase reply or a stream message
        void touch(const clock::time_point now) noexcept
        {
            last_ = now;
        }

        void set_debug_mode(const bool debug_mode) noexcept
        {
            debug_mode_ = debug_mode;
        }

        bool debug_mode() const noexcept
        {
            return debug_mode_;
        }

        clock::duration timeout() const noexcept
        {
            return timeout_;
        }

        // Since the last touch; nullopt before the first
        std::optional<clock::duration> silence(const clock::time_point now) const noexcept
        {
            if (!last_)
            {
                return std::nullopt;
            }
            return now - *last_;
        }

        // Whether a phase started at `started` has timed out by `now`: silent for the timeout since the later of its
        // start and the last touch
        bool timed_out(const clock::time_point started, const clock::time_point now) const noexcept
        {
            if (debug_mode_)
            {
                return false;
            }
            return now - deadline_base(started) >= timeout_;
        }

        // When a phase started at `started` times out if nothing arrives; nullopt in debug mode
        std::optional<clock::time_point> deadline(const clock::time_point started) const noexcept
        {
            if (debug_mode_)
            {
                return std::nullopt;
            }
            return deadline_base(started) + timeout_;
        }

    private:
        clock::time_point deadline_base(const clock::time_point started) const noexcept
        {
            return last_ && *last_ > started ? *last_ : started;
        }

        clock::duration timeout_;
        bool debug_mode_ = false;
        std::optional<clock::time_point> last_;
    };
} // namespace avis::world

#endif
