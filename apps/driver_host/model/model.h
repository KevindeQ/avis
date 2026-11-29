#ifndef AVIS_DRIVER_HOST_MODEL_MODEL_H
#define AVIS_DRIVER_HOST_MODEL_MODEL_H

// A driving model (docs/design/05a-driver-host.md §2): it moves its own vehicle, perceives, plans and decides. Models
// are C++ compiled into the host and registered by name (registry.h); there's no ABI to keep stable.
//
// Every call happens on the step executor: reset at load, then per step advance and observe. A returned error, an
// exception or an invalid output makes the step a host_fault (§8). Determinism (03 §6): no global mutable state, no
// wall clock in logic, randomness from context::seed only, no work running after a call returns.

#include "driver_host/model/context.h"
#include "driver_host/model/parameter_node.h"
#include "driver_host/model/sensor_sample_view.h"
#include "driver_host/model/types.h"

#include "avis/error.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace avis::driver_host::model
{
    struct advance_input
    {
        std::uint64_t step_index = 0;
        std::int64_t time_ns = 0; // t_k
        std::int64_t delta_time_ns = 0; // 0 at step 0
    };

    struct observation
    {
        std::uint64_t step_index = 0;
        std::int64_t time_ns = 0; // t_k
        // The step's samples, in the order of context::sensors. A sensor whose capture isn't due has none.
        std::span<const sensor_sample_view> samples;
        std::span<const contact> contacts; // the vehicle's, at t_k
        bool on_drivable = true; // the whole footprint

        // The sample of a sensor, or nullptr when it has none this step
        const sensor_sample_view* sample(const std::string_view sensor) const noexcept
        {
            const auto found = std::ranges::find(samples, sensor, &sensor_sample_view::name);
            return found != samples.end() ? &*found : nullptr;
        }
    };

    class driving_model
    {
    public:
        virtual ~driving_model() = default;

        // At load, with the spawn's state (step 0's). An error fails the load.
        virtual result<void> reset(const vehicle_state& initial) = 0;

        // Phase 1: moves the vehicle over (t_{k−1}, t_k] and returns its state at t_k. Step 0 returns the initial
        // state unchanged. Never sees the others at t_k.
        virtual result<vehicle_state> advance(const advance_input& input) = 0;

        // Phase 2: perceives at t_k, decides for (t_k, t_{k+1}], and writes belief, drawing, signals and events
        virtual result<void> observe(const observation& input) = 0;
    };

    struct model_info
    {
        std::string_view name; // unique in the host; the host setup's model.name
        std::string_view version;
        std::string_view description;
        std::string_view parameters_schema; // YAML text (§4); empty: no parameters

        // A new instance. `parameters` has the schema's defaults filled in. An exception, or a null pointer, fails the
        // load.
        std::unique_ptr<driving_model> (*create)(context& context, const parameter_node& parameters) = nullptr;
    };
} // namespace avis::driver_host::model

#endif
