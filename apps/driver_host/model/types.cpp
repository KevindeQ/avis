#include "driver_host/model/types.h"

#include "driver_host/model/request_error.h"

#include <utility>

namespace avis::driver_host::model
{
    std::string_view to_string(const sensor_kind kind) noexcept
    {
        switch (kind)
        {
        case sensor_kind::camera:
            return "camera";
        case sensor_kind::lidar:
            return "lidar";
        case sensor_kind::gnss_imu:
            return "gnss_imu";
        }
        return "unknown";
    }

    error make_error(const request_error_kind kind, std::string message, const std::source_location location)
    {
        return error{
            .domain = error_domain::model,
            .code = std::to_underlying(kind),
            .message = std::move(message),
            .location = location,
        };
    }

    bool is_error(const error& failure, const request_error_kind kind) noexcept
    {
        return failure.domain == error_domain::model && failure.code == std::to_underlying(kind);
    }
} // namespace avis::driver_host::model
