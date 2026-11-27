#include "avis/dataset/error.h"

#include <utility>

namespace avis::dataset
{
    std::string_view to_string(const dataset_error_kind kind) noexcept
    {
        switch (kind)
        {
        case dataset_error_kind::ok:
            return "ok";
        case dataset_error_kind::pack_invalid:
            return "pack_invalid";
        case dataset_error_kind::stream_layout_mismatch:
            return "stream_layout_mismatch";
        case dataset_error_kind::record_out_of_range:
            return "record_out_of_range";
        case dataset_error_kind::blob_invalid:
            return "blob_invalid";
        case dataset_error_kind::hash_mismatch:
            return "hash_mismatch";
        }
        return "unknown";
    }

    avis::error make_error(const dataset_error_kind kind, std::string message, const std::source_location location)
    {
        return avis::error{
            .domain = error_domain::dataset,
            .code = static_cast<std::int32_t>(kind),
            .message = std::move(message),
            .location = location,
        };
    }

    bool is_error(const avis::error& error, const dataset_error_kind kind) noexcept
    {
        return error.domain == error_domain::dataset && error.code == static_cast<std::int32_t>(kind);
    }
} // namespace avis::dataset
