// The virtual clock's state machine (docs/design/03-simulation-core.md §3)

#include "avis/simulation/clock.h"

#include "avis/detail/check.h"
#include "avis/finite_state_machine.h"

#include <format>
#include <utility>
#include <variant>
#include <vector>

namespace avis::simulation
{
    namespace
    {
        // States
        struct stopped_state
        {};
        struct loading_state
        {};
        struct running_state
        {};
        struct paused_state
        {};

        // Events
        struct start_event
        {
            bool valid = false;
        };
        struct run_ready_event
        {};
        struct load_failed_event
        {};
        struct pause_event
        {};
        struct resume_event
        {};
        struct stop_event
        {};
        struct end_of_data_event
        {};

        // The start guard: the caller's validation of the run files
        struct run_files_valid
        {
            template<typename Context, typename State>
            bool operator()(Context&, const start_event& event, State&) const noexcept
            {
                return event.valid;
            }
        };

        struct no_context
        {};

        // 03 §3's diagram. marker, failure and fault are pause_event with a different pause reason; retry_succeeded
        // is resume_event, so each arrow of the diagram is one transition here.
        using clock_machine = state_machine<no_context,
            transition<stopped_state, start_event, loading_state, run_files_valid>,
            transition<loading_state, run_ready_event, running_state>,
            transition<loading_state, load_failed_event, stopped_state>,
            transition<running_state, pause_event, paused_state>,
            transition<paused_state, resume_event, running_state>,
            transition<running_state, stop_event, stopped_state>,
            transition<paused_state, stop_event, stopped_state>,
            transition<running_state, end_of_data_event, stopped_state>>;

        clock_state to_clock_state(const clock_machine::state_type& state) noexcept
        {
            return std::visit(
                []<typename State>(const State&) noexcept
                {
                    if constexpr (std::same_as<State, stopped_state>)
                    {
                        return clock_state::stopped;
                    }
                    else if constexpr (std::same_as<State, loading_state>)
                    {
                        return clock_state::loading;
                    }
                    else if constexpr (std::same_as<State, running_state>)
                    {
                        return clock_state::running;
                    }
                    else
                    {
                        static_assert(std::same_as<State, paused_state>);
                        return clock_state::paused;
                    }
                },
                state);
        }

        error not_allowed(const std::string_view event, const clock_state state)
        {
            return make_error(
                generic_error_kind::logic_error, std::format("{} isn't allowed while {}", event, to_string(state)));
        }
    } // namespace

    std::string_view to_string(const clock_state state) noexcept
    {
        switch (state)
        {
        case clock_state::stopped:
            return "stopped";
        case clock_state::loading:
            return "loading";
        case clock_state::running:
            return "running";
        case clock_state::paused:
            return "paused";
        }
        return "unknown";
    }

    std::string_view to_string(const pause_cause cause) noexcept
    {
        switch (cause)
        {
        case pause_cause::user:
            return "user";
        case pause_cause::marker:
            return "marker";
        case pause_cause::failure:
            return "failure";
        case pause_cause::fault:
            return "fault";
        }
        return "unknown";
    }

    struct simulation_clock_state::impl
    {
        clock_machine machine{ stopped_state{}, no_context{} };
        std::optional<simulation::pause_reason> reason;
        bool single_step_pending = false;
        bool notifying = false;
        std::vector<state_listener> listeners;

        clock_state state() const noexcept
        {
            return to_clock_state(machine.state());
        }

        // Dispatches an event; on a change, updates the pause data and notifies the listeners
        template<typename Event>
        result<void> dispatch(const std::string_view name,
            const Event& event,
            std::optional<simulation::pause_reason> next_reason = std::nullopt)
        {
            const clock_state previous = state();
            if (!AVIS_CHECK("simulation", !notifying, "simulation_clock_state: a state listener sent an event"))
            {
                return std::unexpected{ make_error(generic_error_kind::logic_error,
                    std::format("{} was sent from a state listener", name)) };
            }
            if (!machine.dispatch(event))
            {
                return std::unexpected{ not_allowed(name, previous) };
            }

            const clock_state next = state();
            if (next == clock_state::paused)
            {
                reason = std::move(next_reason);
            }
            else
            {
                reason.reset();
                single_step_pending = false;
            }

            // Resets the flag also when a listener throws
            struct notifying_scope
            {
                bool& flag;
                explicit notifying_scope(bool& value) noexcept : flag{ value }
                {
                    flag = true;
                }
                ~notifying_scope()
                {
                    flag = false;
                }
                notifying_scope(const notifying_scope&) = delete;
                notifying_scope& operator=(const notifying_scope&) = delete;
            };

            const notifying_scope scope{ notifying };
            for (auto& listener : listeners)
            {
                listener(previous, next);
            }
            return {};
        }
    };

    simulation_clock_state::simulation_clock_state() : impl_{ std::make_unique<impl>() } {}

    simulation_clock_state::~simulation_clock_state() = default;
    simulation_clock_state::simulation_clock_state(simulation_clock_state&&) noexcept = default;
    simulation_clock_state& simulation_clock_state::operator=(simulation_clock_state&&) noexcept = default;

    result<void> simulation_clock_state::start(const result<void>& validation)
    {
        // The state comes first: a start while running is a logic error whatever the validation says
        if (impl_->state() == clock_state::stopped && !validation)
        {
            return std::unexpected{ validation.error() };
        }
        return impl_->dispatch("start", start_event{ validation.has_value() });
    }

    result<void> simulation_clock_state::run_ready()
    {
        return impl_->dispatch("run_ready", run_ready_event{});
    }

    result<void> simulation_clock_state::load_failed()
    {
        return impl_->dispatch("load_failed", load_failed_event{});
    }

    result<void> simulation_clock_state::pause()
    {
        return impl_->dispatch("pause", pause_event{}, simulation::pause_reason{ .cause = pause_cause::user });
    }

    result<void> simulation_clock_state::marker(std::string marker_kind, const step_index step, std::string message)
    {
        return impl_->dispatch("marker",
            pause_event{},
            simulation::pause_reason{ .cause = pause_cause::marker,
                .marker_kind = std::move(marker_kind),
                .step = step,
                .message = std::move(message) });
    }

    result<void> simulation_clock_state::failure(std::string message)
    {
        return impl_->dispatch("failure",
            pause_event{},
            simulation::pause_reason{ .cause = pause_cause::failure, .message = std::move(message) });
    }

    result<void> simulation_clock_state::fault(std::string message)
    {
        return impl_->dispatch(
            "fault", pause_event{}, simulation::pause_reason{ .cause = pause_cause::fault, .message = std::move(message) });
    }

    result<void> simulation_clock_state::resume()
    {
        return impl_->dispatch("resume", resume_event{});
    }

    result<void> simulation_clock_state::retry_succeeded()
    {
        return impl_->dispatch("retry_succeeded", resume_event{});
    }

    result<void> simulation_clock_state::stop()
    {
        return impl_->dispatch("stop", stop_event{});
    }

    result<void> simulation_clock_state::end_of_data()
    {
        return impl_->dispatch("end_of_data", end_of_data_event{});
    }

    result<void> simulation_clock_state::single_step()
    {
        const clock_state current = impl_->state();
        if (current != clock_state::paused)
        {
            return std::unexpected{ not_allowed("single_step", current) };
        }
        if (impl_->single_step_pending)
        {
            return std::unexpected{
                make_error(generic_error_kind::logic_error, "single_step isn't allowed while a single step is pending")
            };
        }
        impl_->single_step_pending = true;
        return {};
    }

    bool simulation_clock_state::consume_single_step() noexcept
    {
        return std::exchange(impl_->single_step_pending, false);
    }

    clock_state simulation_clock_state::state() const noexcept
    {
        return impl_->state();
    }

    bool simulation_clock_state::ticks() const noexcept
    {
        const clock_state current = impl_->state();
        return current == clock_state::running || (current == clock_state::paused && impl_->single_step_pending);
    }

    bool simulation_clock_state::single_step_pending() const noexcept
    {
        return impl_->single_step_pending;
    }

    bool simulation_clock_state::editing_allowed() const noexcept
    {
        return impl_->state() == clock_state::stopped;
    }

    const std::optional<pause_reason>& simulation_clock_state::pause_reason() const noexcept
    {
        return impl_->reason;
    }

    void simulation_clock_state::on_state_changed(state_listener listener)
    {
        // Adding a listener while notifying would invalidate the loop over them
        if (!AVIS_CHECK("simulation", !impl_->notifying, "simulation_clock_state: a state listener added a listener"))
        {
            return;
        }
        impl_->listeners.push_back(std::move(listener));
    }
} // namespace avis::simulation
