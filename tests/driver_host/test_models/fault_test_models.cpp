// The fault test models (fault_test_models.h, docs/tasks/21-stepper-and-milestone-1.md §21.4). Built into the Driver
// Host only with AVIS_BUILD_TEST_MODELS.

#include "fault_test_models.h"

#include "driver_host/model/registry.h"

#include "avis/error.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
// After Windows.h
#include <TlHelp32.h>

namespace avis::driver_host::test_models
{
    namespace
    {
        // Volatile, so the compiler keeps the write
        int* volatile null_pointer = nullptr;

        enum class failure
        {
            throws,
            returns_error,
            null_dereference,
            nan_pose,
            wrong_time,
            sleeps
        };

        // Suspends every other thread of the process for `duration`, as a debugger's breakpoint does. Between the
        // first suspension and the last resumption nothing may need a lock another thread might hold (the heap, the
        // log), so the threads are listed before.
        void freeze_process(const std::chrono::milliseconds duration)
        {
            const DWORD self = GetCurrentThreadId();
            const DWORD process = GetCurrentProcessId();
            std::vector<HANDLE> threads;
            const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snapshot == INVALID_HANDLE_VALUE)
            {
                throw std::runtime_error{ "test_sleeps: the process's threads can't be listed" };
            }
            THREADENTRY32 entry{};
            entry.dwSize = sizeof(entry);
            for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
            {
                if (entry.th32OwnerProcessID == process && entry.th32ThreadID != self)
                {
                    if (const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID))
                    {
                        threads.push_back(thread);
                    }
                }
            }
            CloseHandle(snapshot);

            for (const HANDLE thread : threads)
            {
                SuspendThread(thread);
            }
            Sleep(static_cast<DWORD>(duration.count()));
            for (const HANDLE thread : threads)
            {
                ResumeThread(thread);
            }
            for (const HANDLE thread : threads)
            {
                CloseHandle(thread);
            }
        }

        // Parked at its spawn; fails as `kind` says in `phase_` at `at_step_`
        class fault_model final : public model::driving_model
        {
        public:
            fault_model(const failure kind, const std::string_view name, const model::parameter_node& parameters) :
                kind_{ kind },
                name_{ name },
                at_step_{ static_cast<std::uint64_t>(parameters.integer("at_step")) }
            {
                if (kind_ == failure::nan_pose || kind_ == failure::wrong_time)
                {
                    phase_ = "advance";
                }
                else
                {
                    phase_ = parameters.text("phase");
                }
                if (kind_ == failure::sleeps)
                {
                    duration_ =
                        std::chrono::milliseconds{ static_cast<std::int64_t>(parameters.number("duration") * 1000.0) };
                    freeze_ = parameters.boolean("freeze_process");
                }
            }

            result<void> reset(const model::vehicle_state& initial) override
            {
                state_ = initial;
                return {};
            }

            result<model::vehicle_state> advance(const model::advance_input& input) override
            {
                model::vehicle_state state = state_;
                state.time_ns = input.time_ns;
                state.linear_velocity.setZero();
                state.angular_velocity.setZero();
                state.acceleration.setZero();
                state.speed = 0.0;
                state.discontinuity = false;
                if (input.step_index == at_step_ && phase_ == "advance")
                {
                    if (kind_ == failure::nan_pose)
                    {
                        state.pose.position.x() = std::numeric_limits<double>::quiet_NaN();
                        return state;
                    }
                    if (kind_ == failure::wrong_time)
                    {
                        state.time_ns = input.time_ns + 1;
                        return state;
                    }
                    if (auto failed = act(input.step_index); !failed)
                    {
                        return std::unexpected{ std::move(failed).error() };
                    }
                }
                return state;
            }

            result<void> observe(const model::observation& input) override
            {
                if (input.step_index == at_step_ && phase_ == "observe")
                {
                    return act(input.step_index);
                }
                return {};
            }

        private:
            result<void> act(const std::uint64_t step)
            {
                switch (kind_)
                {
                case failure::throws:
                    throw std::runtime_error{ std::format("{}: thrown at step {} in {}", name_, step, phase_) };
                case failure::returns_error:
                    return std::unexpected{ make_error(
                        generic_error_kind::logic_error,
                        std::format("{}: failed at step {} in {}", name_, step, phase_)) };
                case failure::null_dereference:
                    *null_pointer = 1;
                    return {};
                case failure::sleeps:
                    if (freeze_)
                    {
                        freeze_process(duration_);
                    }
                    else
                    {
                        std::this_thread::sleep_for(duration_);
                    }
                    return {};
                default:
                    return {};
                }
            }

            failure kind_;
            std::string_view name_;
            std::uint64_t at_step_;
            std::string phase_;
            std::chrono::milliseconds duration_{ 0 };
            bool freeze_ = false;
            model::vehicle_state state_;
        };

        // ---- The models' infos

        constexpr std::string_view throws_schema = R"(avis_parameters: 1
fields:
  at_step: { type: integer, default: 10, minimum: 0, description: "The step the model fails at" }
  phase: { type: enum, values: [advance, observe], default: observe, description: "The call it fails in" }
)";

        constexpr std::string_view advance_only_schema = R"(avis_parameters: 1
fields:
  at_step: { type: integer, default: 10, minimum: 0, description: "The step the model fails at" }
)";

        constexpr std::string_view sleeps_schema = R"(avis_parameters: 1
fields:
  at_step: { type: integer, default: 10, minimum: 0, description: "The step the model sleeps at" }
  phase: { type: enum, values: [advance, observe], default: observe, description: "The call it sleeps in" }
  duration: { type: number, default: 10.0, minimum: 0.0, maximum: 3600.0, unit: s, description: "How long it sleeps" }
  freeze_process: { type: boolean, default: false, description: "Suspends the host's other threads while it sleeps, as a breakpoint does" }
)";

        template<failure Kind>
        std::unique_ptr<model::driving_model> create(model::context&, const model::parameter_node& parameters);

#define AVIS_FAULT_TEST_MODEL(kind, model_name, model_description, model_schema)     \
    template<>                                                                       \
    std::unique_ptr<model::driving_model> create<failure::kind>(                     \
        model::context&, const model::parameter_node& parameters)                    \
    {                                                                                \
        return std::make_unique<fault_model>(failure::kind, model_name, parameters); \
    }                                                                                \
    constexpr model::model_info kind##_info{                                         \
        .name = model_name,                                                          \
        .version = "1.0.0",                                                          \
        .description = model_description,                                            \
        .parameters_schema = model_schema,                                           \
        .create = create<failure::kind>,                                             \
    };                                                                               \
    AVIS_REGISTER_MODEL(kind##_info)

        AVIS_FAULT_TEST_MODEL(throws, "test_throws", "Test: parked; throws a C++ exception at a step", throws_schema);
        AVIS_FAULT_TEST_MODEL(
            returns_error, "test_returns_error", "Test: parked; returns an error at a step", throws_schema);
        AVIS_FAULT_TEST_MODEL(
            null_dereference,
            "test_null_dereference",
            "Test: parked; writes through a null pointer at a step (an access violation)",
            throws_schema);
        AVIS_FAULT_TEST_MODEL(
            nan_pose, "test_nan_pose", "Test: parked; advance reports a NaN position at a step", advance_only_schema);
        AVIS_FAULT_TEST_MODEL(
            wrong_time,
            "test_wrong_time",
            "Test: parked; advance reports a state 1 ns after t_k at a step",
            advance_only_schema);
        AVIS_FAULT_TEST_MODEL(
            sleeps,
            "test_sleeps",
            "Test: parked; sleeps at a step, optionally with the host's other threads suspended",
            sleeps_schema);

#undef AVIS_FAULT_TEST_MODEL
    } // namespace
} // namespace avis::driver_host::test_models
