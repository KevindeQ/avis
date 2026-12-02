#include "simulation/lockstep_status.h"

#include <format>

namespace avis::workbench::simulation
{
    std::string_view to_string(const lockstep_failure failure) noexcept
    {
        switch (failure)
        {
        case lockstep_failure::world_silent:
            return "world_silent";
        case lockstep_failure::stream_incomplete:
            return "stream_incomplete";
        case lockstep_failure::host_unresponsive:
            return "host_unresponsive";
        case lockstep_failure::host_fault:
            return "host_fault";
        case lockstep_failure::host_lost:
            return "host_lost";
        case lockstep_failure::world_lost:
            return "world_lost";
        case lockstep_failure::protocol_error:
            return "protocol_error";
        case lockstep_failure::data_error:
            return "data_error";
        case lockstep_failure::world_fault:
            return "world_fault";
        case lockstep_failure::request_failed:
            return "request_failed";
        case lockstep_failure::load_failed:
            return "load_failed";
        }
        return "unknown";
    }

    avis::simulation::step_failure_kind kind_of(const lockstep_failure failure) noexcept
    {
        switch (failure)
        {
        case lockstep_failure::host_fault:
        case lockstep_failure::host_lost:
        case lockstep_failure::world_lost:
        case lockstep_failure::data_error:
        case lockstep_failure::world_fault:
        case lockstep_failure::load_failed:
            return avis::simulation::step_failure_kind::fault;
        default:
            return avis::simulation::step_failure_kind::failure;
        }
    }

    std::string_view to_string(const process_status status) noexcept
    {
        switch (status)
        {
        case process_status::connected:
            return "connected";
        case process_status::loading:
            return "loading";
        case process_status::busy:
            return "busy";
        case process_status::waiting:
            return "waiting";
        case process_status::unresponsive:
            return "unresponsive";
        case process_status::faulted:
            return "faulted";
        case process_status::disconnected:
            return "disconnected";
        case process_status::suspended:
            return "suspended?";
        case process_status::stale:
            return "available (stale)";
        }
        return "unknown";
    }

    std::string describe(const run_failure& failure)
    {
        std::string text = failure.process;
        if (failure.failure)
        {
            text += std::format("{}{}", text.empty() ? "" : ": ", to_string(*failure.failure));
        }
        if (failure.step)
        {
            text += std::format(" at step {}", *failure.step);
        }
        if (!failure.message.empty())
        {
            text += std::format("{}{}", text.empty() ? "" : ": ", failure.message);
        }
        return text;
    }
} // namespace avis::workbench::simulation
