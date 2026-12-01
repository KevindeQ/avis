#ifndef AVIS_WORKBENCH_SIMULATION_WAIT_FOR_H
#define AVIS_WORKBENCH_SIMULATION_WAIT_FOR_H

// Blocking on a sender with a stop token, for the connection thread (docs/design/12-workbench.md §6.2)

#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <utility>

namespace avis::workbench::simulation
{
    // threading::sync_wait_result, ended by `stop`: the operation is stopped, and the result is
    // generic_error_kind::cancelled
    template<stdexec::sender Sender>
    auto wait_for(Sender&& sender, const stdexec::inplace_stop_token stop)
    {
        return threading::sync_wait_result(
            stdexec::write_env(std::forward<Sender>(sender), stdexec::prop{ stdexec::get_stop_token, stop }));
    }
} // namespace avis::workbench::simulation

#endif
