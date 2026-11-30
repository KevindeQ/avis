#ifndef AVIS_SHARED_APPLICATION_HASH_FILE_H
#define AVIS_SHARED_APPLICATION_HASH_FILE_H

// The file of --record-hashes (docs/design/03-simulation-core.md §6): one per process, that two runs can be compared
// by (avis-hashdiff). One line per item, tab-separated:
//
//   run  step  kind  name  sequence  hash
//
// run counts the process's loads from 1; hash is an xxh3 as 16 hexadecimal digits. A line starting with # is a comment.
// A tab, line break or backslash in a name is escaped with a backslash. What the lines are, and in which order, is each
// process's (the World's and the Driver Host's record_hashes.h).
//
// Not thread-safe.

#include "avis/error.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <string_view>

namespace avis::application
{
    // The xxh3 of a sample's frame. An image's is over its decoded pixels, so raw and QOI deliveries hash the same (a
    // PNG or JPEG as stored).
    std::uint64_t sample_hash(std::span<const std::byte> frame);

    // The sequence in a frame's header; 0 for what isn't a frame
    std::uint64_t sequence_of(std::span<const std::byte> frame);

    class hash_file
    {
    public:
        // Creates the file, replacing one that's there; invalid_configuration when it can't
        static result<std::unique_ptr<std::ostream>> create(const std::filesystem::path& path);

        // `process` is in the first comment ("world"), and `logger` gets the error when a write fails
        hash_file(std::unique_ptr<std::ostream> output, std::string_view process, std::string logger);

        // A load starts: the next lines' run
        void begin_run() noexcept
        {
            ++run_;
        }

        void write(
            std::uint64_t step,
            std::string_view kind,
            std::string_view name,
            std::uint64_t sequence,
            std::uint64_t hash);

        // What was written of `step` is in the file; a failure is logged once
        void flush(std::uint64_t step);

    private:
        std::unique_ptr<std::ostream> output_;
        std::string logger_;
        std::uint64_t run_ = 0;
        bool failed_ = false;
    };
} // namespace avis::application

#endif
