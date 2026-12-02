#include "simulation/lockstep_watches.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/diagnostics.h"

#include <utility>

namespace avis::workbench::simulation
{
    result<std::unique_ptr<lockstep_watches>> lockstep_watches::declare(
        network::session& session,
        const std::string_view session_id,
        const std::string_view world_id,
        const std::span<const std::string> host_ids,
        lockstep_coordinator& coordinator)
    {
        namespace keys = network::keys;
        std::unique_ptr<lockstep_watches> watches{ new lockstep_watches };

        // The World's heartbeat; one that can't be read is still a sign of life
        auto status_key = keys::world_status(session_id, world_id);
        if (!status_key)
        {
            return std::unexpected{ std::move(status_key).error() };
        }
        auto status = session.declare_subscriber(
            *status_key,
            [&coordinator](const network::message_view sample)
            {
                auto decoded = network::decode_message<network::protocol::world_status>(sample.payload());
                if (decoded)
                {
                    coordinator.report_world_status(decoded->second);
                }
                else
                {
                    coordinator.note_activity();
                }
            });
        if (!status)
        {
            return std::unexpected{ std::move(status).error() };
        }
        watches->subscribers_.push_back(std::move(*status));

        auto world_key = keys::world_liveliness(world_id);
        if (!world_key)
        {
            return std::unexpected{ std::move(world_key).error() };
        }
        auto world = session.watch_liveliness(
            *world_key,
            [&coordinator](std::string_view, const network::liveliness_event event)
            { coordinator.report_world_liveliness(event == network::liveliness_event::appeared); });
        if (!world)
        {
            return std::unexpected{ std::move(world).error() };
        }
        watches->watches_.push_back(std::move(*world));

        for (std::size_t i = 0; i < host_ids.size(); ++i)
        {
            auto host_status_key = keys::host_status(session_id, host_ids[i]);
            auto token_key = keys::session_host_liveliness(session_id, host_ids[i]);
            if (!host_status_key || !token_key)
            {
                return std::unexpected{ (!host_status_key ? host_status_key : token_key).error() };
            }
            auto heartbeat = session.declare_subscriber(
                *host_status_key, [&coordinator, i](network::message_view) { coordinator.report_host_status(i); });
            if (!heartbeat)
            {
                return std::unexpected{ std::move(heartbeat).error() };
            }
            watches->subscribers_.push_back(std::move(*heartbeat));
            auto token = session.watch_liveliness(
                *token_key,
                [&coordinator, i](std::string_view, const network::liveliness_event event)
                { coordinator.report_host_liveliness(i, event == network::liveliness_event::appeared); });
            if (!token)
            {
                return std::unexpected{ std::move(token).error() };
            }
            watches->watches_.push_back(std::move(*token));
        }
        return watches;
    }
} // namespace avis::workbench::simulation
