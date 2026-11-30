#ifndef AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_CONFORMANCE_H
#define AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_CONFORMANCE_H

// The contract every driving model honours (docs/design/05a-driver-host.md §2.1), checked by running it:
//
// - its info is complete, its schema parses and its defaults validate;
// - it loads and runs without an error, an exception or an invalid output; step 0 returns the initial state unchanged;
// - a second run with the same seed is the same, bit by bit: states, requests, signals, events and published frames.
//   It runs more slowly, at moments of its own, so a model that reads a clock for its logic differs;
// - so is a run with every debug layer it knows enabled, apart from the frames.
//
// A clock too coarse to change within the suite's waits isn't found; reviews cover that.

#include "driver_host/model/model.h"
#include "driver_host/model_testing/fake_world.h"
#include "driver_host/model_testing/model_bench.h"
#include "driver_host/model_testing/scripted_samples.h"

#include <cstdint>
#include <string>
#include <vector>

namespace avis::driver_host::model_testing
{
    struct conformance_case
    {
        std::string name;
        const fake_world* world = nullptr; // each run has its copy
        bench_options options;
        scripted_samples samples;
        std::uint64_t steps = 60;
        // The model may fail with an error (never with an exception), then in every run the same
        bool may_fail = false;
    };

    // What's broken, or nothing
    std::vector<std::string> check_info(const model::model_info& info);
    std::vector<std::string> check_conformance(const model::model_info& info, const conformance_case& run);
} // namespace avis::driver_host::model_testing

#endif
