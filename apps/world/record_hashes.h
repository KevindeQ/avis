#ifndef AVIS_WORLD_RECORD_HASHES_H
#define AVIS_WORLD_RECORD_HASHES_H

// --record-hashes (docs/design/05-world.md §13, 03 §6): what each step gave, as a file that two runs can be compared
// by. One line per item, tab-separated:
//
//   run  step  kind  name  sequence  hash
//
// - run counts the loads of the process from 1; hash is an xxh3 as 16 hexadecimal digits.
// - A step's lines are in this order: sample (name {host}/{sensor}), stream (name: the channel, or objects/{host}),
//   request (the World's reply to a host's request; name {host}/{request}, sequence the request index), and reply (its
//   step_result). Samples and stream messages are in publication order, requests in host and index order.
// - A line starting with # is a comment. A tab, line break or backslash in a name is escaped with a backslash.
//
// What's hashed: whole frames, except that a step_result has no timings (A-94), and an image is hashed as its decoded
// pixels, so raw and QOI deliveries hash the same (a PNG or JPEG as stored). Not in the file, since they depend on
// timing or on the session: a retry's re-publication, a step that ended with a silent or lost host, fetches by key
// (tile, asset) and captures.
//
// Threads: any. A step's lines are in the file when step() returns.

#include "avis/error.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

namespace avis::world
{
    // The xxh3 of a sample's frame, an image's over its decoded pixels
    std::uint64_t sample_hash(std::span<const std::byte> frame);

    // The xxh3 of a step_result without its timings
    std::uint64_t result_hash(network::protocol::world::step_result result);

    class record_hashes
    {
    public:
        struct item
        {
            std::string name;
            std::span<const std::byte> frame;
        };

        // Creates the file, replacing one that's there; invalid_configuration when it can't
        static result<std::unique_ptr<record_hashes>> create(const std::filesystem::path& path);

        explicit record_hashes(std::unique_ptr<std::ostream> output);

        // A load starts: the next step's run
        void begin_run();

        // The World's reply to a host's request; written with the step the request names. A repeated request with the
        // same reply is one line.
        void request_answered(
            const network::protocol::world_host::request_prefix& prefix,
            std::string_view request,
            std::span<const std::byte> reply);

        void step(
            std::span<const item> samples,
            std::span<const item> stream,
            const network::protocol::world::step_result& result);

    private:
        struct line
        {
            std::uint64_t step = 0;
            std::string name;
            std::uint64_t sequence = 0;
            std::uint64_t hash = 0;
        };

        void write(std::string_view kind, const line& entry);

        std::mutex mutex_;
        std::unique_ptr<std::ostream> output_;
        std::uint64_t run_ = 0;
        bool failed_ = false;
        // Step, host, request index, request, hash: the order they're written in
        std::set<std::tuple<std::uint64_t, std::string, std::uint32_t, std::string, std::uint64_t>> requests_;
    };
} // namespace avis::world

#endif
