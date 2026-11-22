#ifndef AVIS_SIMULATION_RUN_FILE_HASH_H
#define AVIS_SIMULATION_RUN_FILE_HASH_H

// Hashes and changed files (docs/design/04-scenario-and-dataset.md §2.6): the scenario pins each setup it references
// by content hash, and a host setup each mesh it names. On open, a file that changed since it was pinned is shown as
// changed, and the run proceeds only after the user accepts the new version.

#include "avis/simulation/load_result.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::simulation
{
    // xxh3-64 over a file's bytes (seed 0)
    std::uint64_t content_hash(std::span<const std::byte> bytes) noexcept;
    std::uint64_t content_hash(std::string_view text) noexcept;

    // The same as 16 lowercase hexadecimal digits, as run files write it
    std::string content_hash_text(std::span<const std::byte> bytes);
    std::string content_hash_text(std::string_view text);

    enum class pin_state : std::uint8_t
    {
        matches, // the pinned hash is the file's
        changed, // the file changed since it was pinned
        unpinned, // no hash yet (a new file)
        unread // the file couldn't be read (a diagnostic says why); nothing to compare
    };

    std::string_view to_string(pin_state state) noexcept;

    struct pin_status
    {
        // The pin's key path, as in diagnostics: "world.hash", "hosts[0].hash", "host-a.vehicle.contact_mesh.hash"
        std::string path;
        std::filesystem::path file;
        pin_state state = pin_state::matches;
        std::optional<std::uint64_t> pinned;
        std::optional<std::uint64_t> actual; // the hash of the file as read; absent when unread

        bool operator==(const pin_status&) const = default;
    };

    // Every pin of the run, in order: the world setup, then per host its setup, its contact mesh and its display
    // model. A file whose referencing file didn't parse has no pin to check and isn't listed.
    std::vector<pin_status> check_pins(const run_files& run);

    // Whether any pin is changed (the run waits for the user to accept)
    bool has_changed_pins(std::span<const pin_status> pins) noexcept;

    // Sets every changed or unpinned pin to the hash of the file as read, in memory, so the next save writes it.
    // Returns how many pins it set.
    //
    // A host setup whose mesh pins change is itself rewritten by that save, so its own hash changes again: the save
    // (15.6, 15.10) pins the scenario to the host setup as written.
    std::size_t accept_changes(run_files& run);
} // namespace avis::simulation

#endif
