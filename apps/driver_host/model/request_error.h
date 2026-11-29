#ifndef AVIS_DRIVER_HOST_MODEL_REQUEST_ERROR_H
#define AVIS_DRIVER_HOST_MODEL_REQUEST_ERROR_H

// Why a World request of a model failed (docs/design/05a-driver-host.md §2.1, 02a §6.1): errors of error_domain::model.
// A model that can do without the answer checks for `refused` (the host setup switched the privileged request off);
// otherwise it returns the error, which makes the step a host_fault.

#include "avis/error.h"

#include <cstdint>
#include <source_location>
#include <string>

namespace avis::driver_host::model
{
    enum class request_error_kind : std::int32_t
    {
        refused = 1, // a privileged request the host setup switched off
        not_found, // an unknown route or tile
        invalid_request, // the message says which field
        failed, // the World couldn't answer
        unreachable // no answer arrived
    };

    error make_error(
        request_error_kind kind, std::string message, std::source_location location = std::source_location::current());

    bool is_error(const error& failure, request_error_kind kind) noexcept;
} // namespace avis::driver_host::model

#endif
