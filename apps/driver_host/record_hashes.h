#ifndef AVIS_DRIVER_HOST_RECORD_HASHES_H
#define AVIS_DRIVER_HOST_RECORD_HASHES_H

// --record-hashes (docs/design/05a-driver-host.md §10, 03 §6): what each step gave the host and the host gave, in the
// form of application/hash_file.h.
//
// A step's lines are in this order: reply (name advance, sequence the step), sample (name: the sensor; the samples the
// model observes, by sensor and sequence), stream (name: the channel) and reply (name observe).
//
// What's hashed: whole frames, a sample's as the World hashes it; a reply has no timings (A-94). Not in the file: a
// repeat's re-publication, and a phase that the host's own end interrupts.
//
// Threads: the step executor's. A phase's lines are in the file when its reply() returns.

#include "application/hash_file.h"
#include "driver_host/sample_receiver.h"
#include "driver_host/scene_stream.h"

#include "avis/error.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/protocol/world_host/registration.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <ostream>
#include <span>

namespace avis::driver_host
{
    // The xxh3 of a reply without its timings
    std::uint64_t reply_hash(network::protocol::world_host::advance_reply reply);
    std::uint64_t reply_hash(network::protocol::world_host::observe_reply reply);

    class record_hashes
    {
    public:
        // Creates the file, replacing one that's there; invalid_configuration when it can't
        static result<std::unique_ptr<record_hashes>> create(const std::filesystem::path& path);

        explicit record_hashes(std::unique_ptr<std::ostream> output);

        // A load starts: the next step's run
        void begin_run() noexcept
        {
            file_.begin_run();
        }

        // `sensors` by the samples' index
        void samples(
            std::uint64_t step,
            std::span<const received_sample> received,
            std::span<const network::protocol::world_host::subscribed_sensor> sensors);
        void stream(std::uint64_t step, std::span<const stream_frame> frames);
        void reply(const network::protocol::world_host::advance_reply& reply);
        void reply(const network::protocol::world_host::observe_reply& reply);

    private:
        application::hash_file file_;
    };
} // namespace avis::driver_host

#endif
