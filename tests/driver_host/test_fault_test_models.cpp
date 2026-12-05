// The fault test models (docs/tasks/21-stepper-and-milestone-1.md §21.4), in builds with AVIS_BUILD_TEST_MODELS: each
// stays parked and fails at the step its parameters set. What the host does with the faults is
// test_fault_firewall.cpp's and the system tests' (tests/system/model_faults.py); test_null_dereference is only there,
// behind the firewall.

#ifdef AVIS_BUILD_TEST_MODELS

#    include "driver_host/model/registry.h"
#    include "driver_host/model_testing/fake_world.h"
#    include "driver_host/model_testing/model_bench.h"
#    include "driver_host/test_models/fault_test_models.h"
#    include "helpers/runtime_fixture.h"

#    include <catch2/catch_test_macros.hpp>
#    include <catch2/matchers/catch_matchers_string.hpp>

#    include <atomic>
#    include <chrono>
#    include <cstdint>
#    include <string>
#    include <string_view>
#    include <thread>

using namespace avis::driver_host;
using namespace avis::driver_host::model_testing;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
    const model::model_info& info_of(const std::string_view name)
    {
        const model::model_info* const info = model::built_in_models().find(name);
        REQUIRE(info != nullptr);
        return *info;
    }

    bench_options at_start(const fake_world& world, std::string parameters)
    {
        return { .parameters = std::move(parameters), .initial = start_of(*world.find_route("recorded_drive")) };
    }

    // Steps until the first error; its step and message, or the steps taken and "" when there was none
    std::pair<std::uint64_t, std::string> run_until_failure(model_bench& bench, const std::uint64_t steps)
    {
        REQUIRE(bench.load().has_value());
        for (std::uint64_t step = 0; step < steps; ++step)
        {
            const auto done = bench.step();
            if (!done)
            {
                return { step, done.error().message };
            }
        }
        return { steps, "" };
    }
} // namespace

TEST_CASE("Every fault test model is registered", "[driver_host][unit]")
{
    for (const std::string_view name : test_models::fault_test_model_names)
    {
        CAPTURE(name);
        CHECK(model::built_in_models().find(name) != nullptr);
    }
}

TEST_CASE("A fault test model stays parked and fails at its step", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    const auto failure_of = [&](const std::string_view name, std::string parameters)
    {
        model_bench bench{ info_of(name), world, at_start(world, std::move(parameters)) };
        const auto failed = run_until_failure(bench, 30);
        // Parked until then
        CHECK(bench.state().speed == 0.0);
        CHECK(
            (bench.state().pose.position - start_of(*world.find_route("recorded_drive")).pose.position).norm() < 1e-9);
        return failed;
    };

    const auto [thrown_at, thrown] = failure_of("test_throws", "at_step: 7\nphase: advance\n");
    CHECK(thrown_at == 7);
    CHECK_THAT(thrown, ContainsSubstring("test_throws: thrown at step 7 in advance"));

    const auto [error_at, error] = failure_of("test_returns_error", "at_step: 4\n");
    CHECK(error_at == 4);
    CHECK_THAT(error, ContainsSubstring("test_returns_error: failed at step 4 in observe"));

    const auto [nan_at, nan] = failure_of("test_nan_pose", "at_step: 12\n");
    CHECK(nan_at == 12);
    CHECK_THAT(nan, ContainsSubstring("isn't finite"));

    const auto [time_at, time] = failure_of("test_wrong_time", "at_step: 3\n");
    CHECK(time_at == 3);
    CHECK_THAT(time, ContainsSubstring("not at t_3"));

    // Fails at step 0 too, and never with a step after the run
    CHECK(failure_of("test_throws", "at_step: 0\n").first == 0);
    CHECK(failure_of("test_returns_error", "at_step: 100\n") == std::pair<std::uint64_t, std::string>{ 30, "" });
}

TEST_CASE("test_sleeps sleeps at its step without a fault", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    model_bench bench{ info_of("test_sleeps"), world, at_start(world, "at_step: 2\nduration: 0.2\n") };
    REQUIRE(bench.load().has_value());
    for (int step = 0; step < 5; ++step)
    {
        const auto start = std::chrono::steady_clock::now();
        REQUIRE(bench.step().has_value());
        const auto took = std::chrono::steady_clock::now() - start;
        CAPTURE(step);
        if (step == 2)
        {
            CHECK(took >= 190ms);
        }
        else
        {
            CHECK(took < 150ms);
        }
    }
}

TEST_CASE("test_sleeps with freeze_process stops the process's other threads", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    model_bench bench{ info_of("test_sleeps"),
                       world,
                       at_start(world, "at_step: 1\nduration: 0.3\nfreeze_process: true\n") };
    REQUIRE(bench.load().has_value());

    // Another thread's longest pause between two of its iterations
    std::atomic<bool> done{ false };
    std::atomic<std::int64_t> longest_gap_ms{ 0 };
    std::thread watcher{ [&]
                         {
                             auto last = std::chrono::steady_clock::now();
                             while (!done)
                             {
                                 std::this_thread::sleep_for(1ms);
                                 const auto now = std::chrono::steady_clock::now();
                                 const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(now - last);
                                 if (gap.count() > longest_gap_ms)
                                 {
                                     longest_gap_ms = gap.count();
                                 }
                                 last = now;
                             }
                         } };
    std::this_thread::sleep_for(50ms);
    for (int step = 0; step < 3; ++step)
    {
        REQUIRE(bench.step().has_value());
    }
    done = true;
    watcher.join();
    CHECK(longest_gap_ms >= 250);
}

#endif
