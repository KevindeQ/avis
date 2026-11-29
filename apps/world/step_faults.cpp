#include "world/step_faults.h"

#include "avis/rhi/error.h"

namespace avis::world
{
    network::protocol::world::step_status fault_status(const error& failure) noexcept
    {
        using network::protocol::world::step_status;
        switch (failure.domain)
        {
        case error_domain::io:
        case error_domain::parse:
        case error_domain::protocol:
        case error_domain::scene:
        case error_domain::world:
        case error_domain::dataset:
            return step_status::data_error;
        default:
            return step_status::world_fault;
        }
    }

    bool device_removed(const error& failure) noexcept
    {
        return rhi::is_error(failure, rhi::error_kind::device_lost);
    }
} // namespace avis::world
