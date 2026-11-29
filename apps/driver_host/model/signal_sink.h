#ifndef AVIS_DRIVER_HOST_MODEL_SIGNAL_SINK_H
#define AVIS_DRIVER_HOST_MODEL_SIGNAL_SINK_H

#include <string_view>

namespace avis::driver_host::model
{
    // Signals (docs/design/05a-driver-host.md §6.3): numbers the Workbench plots over time, as properties of the
    // vehicle entity
    class signal_sink
    {
    public:
        virtual ~signal_sink() = default;

        // A dotted name ("control.lateral_error"); the last value of a step counts
        virtual void signal(std::string_view name, double value, std::string_view unit = {}) = 0;
    };
} // namespace avis::driver_host::model

#endif
