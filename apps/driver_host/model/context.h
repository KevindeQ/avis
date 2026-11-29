#ifndef AVIS_DRIVER_HOST_MODEL_CONTEXT_H
#define AVIS_DRIVER_HOST_MODEL_CONTEXT_H

// What a model gets from the host (docs/design/05a-driver-host.md §2): a facade over the narrow interfaces of §2.1, and
// the run's facts. A model's parts take only the interfaces they use, not the context. Created with the model and valid
// for the run; used on the step executor only.

#include "driver_host/model/belief_writer.h"
#include "driver_host/model/debug_draw.h"
#include "driver_host/model/event_sink.h"
#include "driver_host/model/privileged_world.h"
#include "driver_host/model/signal_sink.h"
#include "driver_host/model/types.h"
#include "driver_host/model/world_services.h"

#include "avis/log.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::driver_host::model
{
    // The implementations behind a context: the host's, or a test's fakes. They outlive it.
    struct context_interfaces
    {
        world_services& world;
        privileged_world& privileged;
        belief_writer& belief;
        debug_draw& debug;
        signal_sink& signals;
        event_sink& events;
        std::shared_ptr<spdlog::logger> log; // model.<name> (13 §7)
    };

    struct run_facts
    {
        std::uint64_t seed = 0;
        std::int64_t timestep_ns = 0;
        std::uint32_t actuation_delay_steps = 0;
        run_frame frame;
        std::optional<std::string> route;
        unsigned suggested_thread_count = 1;
    };

    class context
    {
    public:
        context(context_interfaces interfaces, run_facts facts) :
            interfaces_{ std::move(interfaces) },
            facts_{ std::move(facts) }
        {}

        context(const context&) = delete;
        context& operator=(const context&) = delete;

        // Always available
        world_services& world() noexcept
        {
            return interfaces_.world;
        }

        // Privileged requests, marked when used; each may be refused
        privileged_world& privileged() noexcept
        {
            return interfaces_.privileged;
        }

        belief_writer& belief() noexcept
        {
            return interfaces_.belief;
        }

        debug_draw& debug() noexcept
        {
            return interfaces_.debug;
        }

        signal_sink& signals() noexcept
        {
            return interfaces_.signals;
        }

        event_sink& events() noexcept
        {
            return interfaces_.events;
        }

        spdlog::logger& log() noexcept
        {
            return *interfaces_.log;
        }

        // The host's seed, from the scenario's and the host's id in it (simulation::host_seed): the only source of
        // randomness a model may use
        std::uint64_t seed() const noexcept
        {
            return facts_.seed;
        }

        std::int64_t timestep_ns() const noexcept
        {
            return facts_.timestep_ns;
        }

        // From the host setup, 0 by default (§5.3): the model applies it
        std::uint32_t actuation_delay_steps() const noexcept
        {
            return facts_.actuation_delay_steps;
        }

        const run_frame& frame() const noexcept
        {
            return facts_.frame;
        }

        // The route the scenario assigned
        std::optional<std::string_view> route() const noexcept
        {
            return facts_.route;
        }

        // The sensors as the World delivers them, in the host setup's order. The host subscribes after reset (02a
        // §3.1), so it's empty in the model's creation and in reset.
        std::span<const sensor_info> sensors() const noexcept
        {
            return sensors_;
        }

        // For the threads a model starts itself (§5.1)
        unsigned suggested_thread_count() const noexcept
        {
            return facts_.suggested_thread_count;
        }

        // The host's, once it has subscribed
        void set_sensors(std::vector<sensor_info> sensors) noexcept
        {
            sensors_ = std::move(sensors);
        }

    private:
        context_interfaces interfaces_;
        run_facts facts_;
        std::vector<sensor_info> sensors_;
    };
} // namespace avis::driver_host::model

#endif
