#ifndef AVIS_STEPPER_RECORD_HASHES_H
#define AVIS_STEPPER_RECORD_HASHES_H

// The stepper's --record-hashes (docs/design/13-build-and-quality.md §6, 03 §6;
// docs/tasks/21-stepper-and-milestone-1.md §21.1): what each committed step gave the Workbench's side, in the form of
// application/hash_file.h, so the Workbench's view of a run can be compared like the World's and the hosts'.
//
// A step's lines are in this order: stream (name {source}/{channel}, the source "world" or the host's scenario id, and
// objects/{host} for the World's ideal_objects records; sequence the stream sequence) in the order they're applied,
// sample (name {host}/{sensor}, sequence the sample sequence) by lidar and sequence, then reply (name step_result,
// sequence the step).
//
// What's hashed: whole frames as they arrived, and the step_result without its timings (A-94). Only committed steps
// are in the file: a failed step's retry, or a step the stepper stopped before, isn't.
//
// Not thread-safe.

#include "application/hash_file.h"

#include "avis/error.h"
#include "avis/network/protocol/world/control.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <ostream>
#include <string_view>

namespace avis::stepper
{
    // The xxh3 of a step_result without its timings
    std::uint64_t result_hash(network::protocol::world::step_result result);

    class record_hashes
    {
    public:
        // Creates the file, replacing one that's there; invalid_configuration when it can't
        static result<std::unique_ptr<record_hashes>> create(const std::filesystem::path& path);

        explicit record_hashes(std::unique_ptr<std::ostream> output);

        // A load starts: the next lines' run
        void begin_run() noexcept
        {
            file_.begin_run();
        }

        void stream(std::uint64_t step, std::string_view name, std::uint64_t sequence, std::uint64_t hash);
        void sample(std::uint64_t step, std::string_view name, std::uint64_t sequence, std::uint64_t hash);

        // The step's last line; the step is in the file when it returns
        void committed(const network::protocol::world::step_result& result);

    private:
        application::hash_file file_;
    };
} // namespace avis::stepper

#endif
