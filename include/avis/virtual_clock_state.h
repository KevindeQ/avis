#ifndef AVIS_VIRTUAL_CLOCK_STATE_H
#define AVIS_VIRTUAL_CLOCK_STATE_H

// The state behind the std::chrono-compatible virtual clock (docs/design/03-simulation-core.md §2): the time of the
// current committed tick. It never advances by itself: the simulation thread sets it when a step commits, so nothing
// reads the wall clock for simulation time (03 §6). One writer (the simulation thread) and any readers.

#include <atomic>
#include <chrono>
#include <cstdint>

namespace avis
{
    class virtual_clock_state
    {
    public:
        using rep = std::int64_t;
        using period = std::nano;
        using duration = std::chrono::duration<rep, period>;

        virtual_clock_state() = default;
        explicit virtual_clock_state(const duration committed) noexcept : committed_{ committed.count() } {}

        virtual_clock_state(const virtual_clock_state&) = delete;
        virtual_clock_state& operator=(const virtual_clock_state&) = delete;

        // The time of the current committed tick
        duration now() const noexcept
        {
            return duration{ committed_.load(std::memory_order_acquire) };
        }

        // Called by the simulation thread when step k commits, with t_k
        void set_committed(const duration time) noexcept
        {
            committed_.store(time.count(), std::memory_order_release);
        }

        // Back to a start time (zero by default), for a new run
        void reset(const duration new_time = duration::zero()) noexcept
        {
            set_committed(new_time);
        }

    private:
        std::atomic<rep> committed_{ 0 };
    };
} // namespace avis

#endif
