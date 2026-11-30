#ifndef AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_MODEL_BENCH_H
#define AVIS_TESTS_DRIVER_HOST_MODEL_TESTING_MODEL_BENCH_H

// A model's run without a host (docs/design/05a-driver-host.md §5.1): it loads a model on a fake_world as the host does
// (parameters with their defaults, create, reset, registration, sensors) and steps it: advance with the state before,
// the host's check of the report, then observe, and the step's frames. Exceptions of the model become errors.

#include "driver_host/model/model.h"
#include "driver_host/model_testing/fake_world.h"
#include "driver_host/model_testing/model_output.h"
#include "driver_host/model_testing/scripted_samples.h"

#include "avis/error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace avis::driver_host::model_testing
{
    struct bench_options
    {
        std::uint64_t seed = 42;
        std::int64_t timestep_ns = 20'000'000;
        std::uint32_t actuation_delay_steps = 0;
        unsigned suggested_thread_count = 2;
        std::string parameters; // the host setup's block, YAML
        model::vehicle_state initial;
        std::vector<std::string> enabled_layers;
        // The vehicle's contacts and footprint at a step
        std::function<std::vector<model::contact>(std::uint64_t step)> contacts;
        std::function<bool(std::uint64_t step)> on_drivable;
        // Before every call of the model
        std::function<void()> before_call;
    };

    struct bench_step
    {
        std::uint64_t step = 0;
        model::vehicle_state state; // as the model reported it
        std::vector<stream_frame> frames;
    };

    class model_bench
    {
    public:
        // `world` outlives the bench
        model_bench(
            const model::model_info& info,
            fake_world& world,
            bench_options options = {},
            scripted_samples samples = {});

        model_bench(const model_bench&) = delete;
        model_bench& operator=(const model_bench&) = delete;

        result<void> load();
        // The next step; after an error the run is over
        result<bench_step> step();

        std::uint64_t next_step() const noexcept
        {
            return next_step_;
        }
        const model::vehicle_state& state() const noexcept
        {
            return state_;
        }
        const model_output& output() const noexcept
        {
            return output_;
        }
        // After load
        model::driving_model& instance() noexcept
        {
            return *model_;
        }

    private:
        result<void> call(const std::function<result<void>()>& model_call) const;
        result<void> advance(const model::advance_input& input);

        const model::model_info& info_;
        fake_world& world_;
        bench_options options_;
        scripted_samples samples_;
        model_output output_;
        model::context context_;
        std::unique_ptr<model::driving_model> model_; // before its context goes

        std::uint64_t next_step_ = 0;
        model::vehicle_state state_; // the last composed one; before step 0 the initial one
    };

    // Whether a bench's error is an exception of the model's
    bool is_exception(const error& failure) noexcept;

    // On a timed route at time 0, with the recording's speed there
    model::vehicle_state start_of(const model::route& route);
} // namespace avis::driver_host::model_testing

#endif
