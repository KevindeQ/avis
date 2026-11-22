// The virtual clock facade (docs/tasks/14-simulation-core.md §14.6): now() is the time of the committed tick

#include "avis/simulation/time.h"
#include "avis/virtual_clock.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <ratio>
#include <thread>
#include <type_traits>

using namespace avis;
using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    // Binds a state to simulation_clock on this thread for the scope, then restores what was bound before
    class bound_state
    {
    public:
        explicit bound_state(virtual_clock_state& state) noexcept : previous_{ simulation_clock::state() }
        {
            simulation_clock::bind_state(state);
        }

        ~bound_state()
        {
            if (previous_ != nullptr)
            {
                simulation_clock::bind_state(*previous_);
            }
            else
            {
                simulation_clock::unbind_state();
            }
        }

        bound_state(const bound_state&) = delete;
        bound_state& operator=(const bound_state&) = delete;

    private:
        virtual_clock_state* previous_;
    };
} // namespace

static_assert(std::is_same_v<simulation_clock::duration, std::chrono::nanoseconds>);
static_assert(std::is_same_v<simulation_clock::period, std::nano>);
static_assert(!simulation_clock::is_steady);
static_assert(std::chrono::is_clock_v<simulation_clock>);

TEST_CASE("virtual_clock: now() is the committed tick's time", "[simulation][unit]")
{
    virtual_clock_state state;
    CHECK(state.now() == 0ns);

    state.set_committed(time_of_step(7, 20ms));
    CHECK(state.now() == 140ms);

    // It doesn't move with wall time
    std::this_thread::sleep_for(50ms);
    CHECK(state.now() == 140ms);

    // Through the std::chrono facade
    const bound_state bound{ state };
    CHECK(simulation_clock::state() == &state);
    CHECK(simulation_clock::now().time_since_epoch() == 140ms);
    std::this_thread::sleep_for(50ms);
    CHECK(simulation_clock::now().time_since_epoch() == 140ms);

    state.set_committed(160ms);
    CHECK(simulation_clock::now().time_since_epoch() == 160ms);

    state.reset();
    CHECK(simulation_clock::now().time_since_epoch() == 0ns);
    state.reset(1s);
    CHECK(state.now() == 1s);

    const virtual_clock_state started{ 40ms };
    CHECK(started.now() == 40ms);
}

TEST_CASE("virtual_clock: a state bound with tls_state_policy is per thread", "[simulation][unit]")
{
    virtual_clock_state main_state{ 100ms };
    const bound_state bound{ main_state };
    REQUIRE(simulation_clock::state() == &main_state);

    virtual_clock_state* seen_before_binding = &main_state;
    simulation_clock::time_point seen_after_binding{};
    std::thread other{ [&]
                       {
                           seen_before_binding = simulation_clock::state();

                           virtual_clock_state other_state{ 7ms };
                           simulation_clock::bind_state(other_state);
                           seen_after_binding = simulation_clock::now();
                           simulation_clock::unbind_state();
                       } };
    other.join();

    CHECK(seen_before_binding == nullptr);
    CHECK(seen_after_binding.time_since_epoch() == 7ms);

    // The other thread's binding didn't touch this one
    CHECK(simulation_clock::state() == &main_state);
    CHECK(simulation_clock::now().time_since_epoch() == 100ms);
}

TEST_CASE("virtual_clock: time_point arithmetic works with std::chrono durations", "[simulation][unit]")
{
    virtual_clock_state state{ time_of_step(50, 20ms) }; // 1 s
    const bound_state bound{ state };

    const simulation_clock::time_point now = simulation_clock::now();
    const simulation_clock::time_point later = now + 20ms;
    CHECK(later - now == 20ms);
    CHECK(later > now);
    CHECK((later - 1s).time_since_epoch() == 20ms);
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(later.time_since_epoch()).count() == 1020);
    CHECK(std::chrono::time_point_cast<std::chrono::seconds>(later).time_since_epoch() == 1s);

    simulation_clock::time_point moved = now;
    moved += 500us;
    moved -= 250us;
    CHECK(moved - now == 250us);

    const std::chrono::duration<double> seconds = later.time_since_epoch();
    CHECK(seconds.count() == Catch::Approx(1.02));

    // simulation_time_point is the same type
    const simulation_time_point t = now;
    CHECK(t.time_since_epoch() == time_of_step(50, 20ms));
    static_assert(std::is_same_v<simulation_time_point, simulation_clock::time_point>);
}

TEST_CASE("virtual_clock: readers on other threads see the committed times in order", "[simulation][unit]")
{
    virtual_clock_state state;
    std::atomic<bool> done{ false };
    std::atomic<bool> ordered{ true };

    std::thread reader{ [&]
                        {
                            auto previous = state.now();
                            while (!done.load(std::memory_order_acquire))
                            {
                                const auto current = state.now();
                                if (current < previous)
                                {
                                    ordered.store(false);
                                }
                                previous = current;
                            }
                        } };

    for (step_index k = 0; k < 20'000; ++k)
    {
        state.set_committed(time_of_step(k, 20ms));
    }
    done.store(true, std::memory_order_release);
    reader.join();

    CHECK(ordered.load());
    CHECK(state.now() == time_of_step(19'999, 20ms));
}
