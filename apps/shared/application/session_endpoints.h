#ifndef AVIS_SHARED_APPLICATION_SESSION_ENDPOINTS_H
#define AVIS_SHARED_APPLICATION_SESSION_ENDPOINTS_H

// What comes and goes with a process's binding to a Workbench session, besides its service's own: the World's requests
// (world/requests/request_server.h), the logs and the telemetry (diagnostics_publisher.h). Called on the service
// thread.

#include "avis/error.h"

#include <cstdint>
#include <string_view>

namespace avis::application
{
    class session_endpoints
    {
    public:
        virtual ~session_endpoints() = default;

        // `id` is the process's in the session: the World's, or the scenario's host id (A-96)
        virtual result<void> bind(std::string_view session_id, std::string_view id) = 0;
        virtual void unbind() = 0;

        // Around a step of the World's (its resume or its replay too), or a phase of the Driver Host's
        virtual void step_started(std::uint64_t /*step*/) {}
        virtual void step_ended() {}
    };
} // namespace avis::application

#endif
