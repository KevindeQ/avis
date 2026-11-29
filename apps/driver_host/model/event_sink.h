#ifndef AVIS_DRIVER_HOST_MODEL_EVENT_SINK_H
#define AVIS_DRIVER_HOST_MODEL_EVENT_SINK_H

#include <string_view>

namespace avis::driver_host::model
{
    // Events (docs/design/05a-driver-host.md §6.4): model_event markers on the timeline, which the developer may have
    // pause the run
    class event_sink
    {
    public:
        virtual ~event_sink() = default;

        virtual void event(std::string_view name, std::string_view message) = 0;
    };
} // namespace avis::driver_host::model

#endif
