#ifndef AVIS_WORLD_REQUESTS_CAPTURE_REQUESTS_H
#define AVIS_WORLD_REQUESTS_CAPTURE_REQUESTS_H

// capture (docs/design/02a-world-host-protocol.md §9, 05 §8.5), for the Workbench and tools: the request, which the
// step executor produces (sensors/sensor_capturer.h), and the fetches of its payloads, kept until the next capture or
// the run's end. Like tile, it relies on a trusted LAN: a capture says nothing about who asks, so "refused for hosts"
// is the Driver Host not having it.
//
// Threads: the request threads. A capture waits for the step executor's thread, one at a time.

#include "world/requests/request_handler.h"
#include "world/requests/tile_requests.h"

#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/capture.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::world
{
    // The last capture's payloads
    class capture_store
    {
    public:
        // Replaces the last capture's; its id, unique in the process
        std::string keep(
            std::shared_ptr<const loaded_run> run,
            std::vector<std::byte> sample,
            std::optional<std::vector<std::byte>> recorded);

        // Empty without it: another capture's, or another run than `run`
        std::vector<std::byte>
            find(const loaded_run* run, std::string_view capture_id, network::keys::capture_part part);

    private:
        std::mutex mutex_;
        std::uint64_t count_ = 0;
        std::string id_;
        std::weak_ptr<const loaded_run> run_;
        std::vector<std::byte> sample_;
        std::optional<std::vector<std::byte>> recorded_;
    };

    class capture_handler final :
        public message_handler<
            network::protocol::world_host::capture_request,
            network::protocol::world_host::capture_reply>
    {
    public:
        capture_handler(run_access& access, capture_store& store, std::string world_id) :
            access_{ access },
            store_{ store },
            world_id_{ std::move(world_id) }
        {}

        std::string_view name() const noexcept override
        {
            return "capture";
        }

        std::optional<request_lane> lane_of(const request_type& /*request*/) const override
        {
            return request_lane{ .name = "capture" };
        }

        reply_type reply_to(const request_type& request) override;

    private:
        run_access& access_;
        capture_store& store_;
        std::string world_id_;
    };

    class capture_payload_handler final : public fetch_handler
    {
    public:
        capture_payload_handler(const run_access& access, capture_store& store) noexcept :
            access_{ access },
            store_{ store }
        {}

        std::string_view name() const noexcept override
        {
            return "capture payload";
        }

        result<network::message_buffer> answer(const request& raw) override;

    private:
        const run_access& access_;
        capture_store& store_;
    };
} // namespace avis::world

#endif
