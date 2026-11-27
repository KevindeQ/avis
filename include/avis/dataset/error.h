#ifndef AVIS_DATASET_ERROR_H
#define AVIS_DATASET_ERROR_H

// Sequence-pack errors in error_domain::dataset (docs/tasks/16-geo-and-world-assets.md, conventions). Errors of the
// layers below pass through unchanged: error_domain::io for files that can't be opened or read.

#include "avis/error.h"

#include <cstdint>
#include <format>
#include <source_location>
#include <string>
#include <string_view>

namespace avis::dataset
{
    enum class dataset_error_kind : std::int32_t
    {
        ok = 0,
        pack_invalid, // a file that doesn't fit its layout or schema: .avs, .avb, manifest.yaml, rig.yaml (04 §4)
        stream_layout_mismatch, // a stream's field layout isn't that of the record type it's read as
        record_out_of_range, // a record index past the end of its stream
        blob_invalid, // a blob file (.avd) or payload that doesn't fit: header, offsets, size, a lidar sweep's layout
        hash_mismatch // a file's xxh3, or the content hash, differs from the manifest's
    };

    std::string_view to_string(dataset_error_kind kind) noexcept;

    avis::error make_error(
        dataset_error_kind kind, std::string message, std::source_location location = std::source_location::current());

    // True when error is in error_domain::dataset with the given kind
    bool is_error(const avis::error& error, dataset_error_kind kind) noexcept;
} // namespace avis::dataset

// Formats a dataset_error_kind by name, for example "blob_invalid"
template<>
struct std::formatter<avis::dataset::dataset_error_kind> : std::formatter<std::string_view>
{
    template<typename FormatContext>
    auto format(const avis::dataset::dataset_error_kind kind, FormatContext& context) const
    {
        return std::formatter<std::string_view>::format(avis::dataset::to_string(kind), context);
    }
};

#endif
