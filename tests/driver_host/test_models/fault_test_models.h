#ifndef AVIS_TESTS_DRIVER_HOST_TEST_MODELS_FAULT_TEST_MODELS_H
#define AVIS_TESTS_DRIVER_HOST_TEST_MODELS_FAULT_TEST_MODELS_H

// The Driver Host's fault test models (docs/tasks/21-stepper-and-milestone-1.md §21.4), registered in builds with the
// CMake option AVIS_BUILD_TEST_MODELS: each stays parked at its spawn and fails, once, at a step its parameters set, so
// the system tests and the Workbench can see 05a §8's fault handling end to end.
//
//   test_throws             throws a std::runtime_error            (at_step, phase)
//   test_returns_error      returns an error                       (at_step, phase)
//   test_null_dereference   writes through a null pointer          (at_step, phase)
//   test_nan_pose           advance reports a NaN position         (at_step)
//   test_wrong_time         advance reports t_k + 1 ns             (at_step)
//   test_sleeps             sleeps in the call, without a fault    (at_step, phase, duration, freeze_process)
//
// `phase` is advance or observe. test_sleeps with freeze_process suspends every other thread of the process while it
// sleeps, heartbeats and Zenoh's threads included, as a debugger's breakpoint does (05a §9).
//
// They break the model rules on purpose (a wall-clock sleep, a fault), so the conformance suite leaves them out.

#include <array>
#include <string_view>

namespace avis::driver_host::test_models
{
    inline constexpr std::array<std::string_view, 6> fault_test_model_names{
        "test_null_dereference", "test_nan_pose", "test_returns_error", "test_sleeps", "test_throws", "test_wrong_time",
    };
} // namespace avis::driver_host::test_models

#endif
