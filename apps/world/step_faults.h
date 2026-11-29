#ifndef AVIS_WORLD_STEP_FAULTS_H
#define AVIS_WORLD_STEP_FAULTS_H

// Which status a failure ends its step with (docs/design/05-world.md §11): bad data (a tile, a pack's file, a message
// over its limit) is data_error, everything else (the GPU's errors, an exception) world_fault. Pure: no thread.

#include "avis/error.h"
#include "avis/network/protocol/world/control.h"

namespace avis::world
{
    network::protocol::world::step_status fault_status(const error& failure) noexcept;

    // The GPU's device was removed: nothing on it works again in this process
    bool device_removed(const error& failure) noexcept;
} // namespace avis::world

#endif
