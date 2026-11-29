#ifndef AVIS_WORLD_ZENOH_SCENE_SINK_H
#define AVIS_WORLD_ZENOH_SCENE_SINK_H

// The World's scene stream over Zenoh (docs/design/02-communication.md §3, §6): zenoh_scene_sink publishes on
// avis/{session}/world/{world_id}/scene/{channel}, reliable, one publisher per channel declared up front. A put that
// fails is logged on the "world" logger: the Workbench's commit waits for the missing sequence and a retry re-publishes
// it (02 §7.3). The samples are sensors/sample_publisher.h's.
//
// Threads: the step executor's.

#include "world/scene_sink.h"

#include "avis/error.h"
#include "avis/network/publisher.h"
#include "avis/network/session.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace avis::world
{
    class zenoh_scene_sink final : public scene_sink
    {
    public:
        // invalid_key_expression for ids that make no key, and the session's declaration errors
        static result<std::unique_ptr<zenoh_scene_sink>>
            create(network::session& session, std::string_view session_id, std::string_view world_id);

        void publish(network::keys::world_scene_channel channel, std::span<const std::byte> frame) override;

    private:
        zenoh_scene_sink() = default;

        static constexpr std::size_t channel_count = 7;
        std::array<std::optional<network::publisher>, channel_count> publishers_;
        std::array<std::string, channel_count> keys_;
    };
} // namespace avis::world

#endif
