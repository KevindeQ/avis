#include "simulation/discovery.h"

#include "simulation/wait_for.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/query.h"
#include "avis/network/scout.h"

#include <algorithm>
#include <format>
#include <set>
#include <thread>
#include <tuple>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace keys = network::keys;
        namespace protocol = network::protocol;
        using std::chrono::milliseconds;
        using std::chrono::steady_clock;

        constexpr const char* logger_name = "workbench";

        error stopped_error()
        {
            return make_error(generic_error_kind::cancelled, "the discovery was stopped");
        }

        void add_problem(discovery_result& result, std::string problem)
        {
            if (!std::ranges::contains(result.problems, problem))
            {
                result.problems.push_back(std::move(problem));
            }
        }

        template<typename Description>
        void add_peer(
            std::vector<discovered_peer<Description>>& peers,
            discovery_result& result,
            const std::uint16_t major,
            const std::string_view key,
            std::string zenoh_id,
            const std::span<const std::byte> frame)
        {
            auto decoded = network::decode_message<Description>(frame);
            if (!decoded)
            {
                add_problem(result, std::format("the reply on '{}' can't be read: {}", key, decoded.error().message));
                return;
            }
            discovered_peer<Description> peer{ .zenoh_id = std::move(zenoh_id),
                                               .description = std::move(decoded->second) };
            peer.compatible = peer.description.protocol_major == major;
            const auto same = std::ranges::find_if(
                peers,
                [&](const discovered_peer<Description>& other)
                { return other.id() == peer.id() && other.zenoh_id == peer.zenoh_id; });
            if (same != peers.end())
            {
                *same = std::move(peer);
                return;
            }
            peers.push_back(std::move(peer));
        }

        template<typename Description>
        void finish_peers(std::vector<discovered_peer<Description>>& peers)
        {
            std::ranges::sort(
                peers,
                [](const auto& left, const auto& right)
                { return std::tie(left.id(), left.zenoh_id) < std::tie(right.id(), right.zenoh_id); });
            for (discovered_peer<Description>& peer : peers)
            {
                peer.conflict =
                    std::ranges::count_if(peers, [&](const auto& other) { return other.id() == peer.id(); }) > 1;
            }
        }

        bool linked(const network::session& session, const network::scouted_node& node)
        {
            return std::ranges::contains(session.connected_nodes(), node.zenoh_id);
        }

        // Scouts, and waits for the links the session's own scouting makes (02 §2)
        result<void> scout_and_link(
            network::session& session,
            const discovery_options& options,
            discovery_result& result,
            const stdexec::inplace_stop_token stop)
        {
            auto nodes = wait_for(network::scout(session.configuration()), stop);
            if (stop.stop_requested())
            {
                return std::unexpected{ stopped_error() };
            }
            if (!nodes)
            {
                // Multicast isn't available: what the configured endpoints linked is still asked
                add_problem(result, std::format("scouting failed: {}", nodes.error().message));
                return {};
            }

            const std::string own = session.zenoh_id();
            const auto deadline = steady_clock::now() + options.link_timeout;
            for (const network::scouted_node& node : *nodes)
            {
                // A link the node made itself counts too, but has none of its locators as the destination, so the
                // linked nodes are looked at as well
                while (node.zenoh_id != own && !linked(session, node) &&
                       !session.connect(node.locators, milliseconds{ 50 }))
                {
                    if (stop.stop_requested())
                    {
                        return std::unexpected{ stopped_error() };
                    }
                    if (!session.is_open() || steady_clock::now() >= deadline)
                    {
                        std::string where;
                        for (const std::string& locator : node.locators)
                        {
                            where += (where.empty() ? "" : ", ") + locator;
                        }
                        add_problem(
                            result,
                            std::format(
                                "a {} at {} answered scouting, but there's no link to it",
                                network::to_string(node.kind),
                                where));
                        break;
                    }
                }
            }
            return {};
        }
    } // namespace

    void add_world(
        discovery_result& result,
        const std::string_view key,
        std::string zenoh_id,
        const std::span<const std::byte> frame)
    {
        add_peer(result.worlds, result, network::workbench_world_protocol.major, key, std::move(zenoh_id), frame);
    }

    void add_host(
        discovery_result& result,
        const std::string_view key,
        std::string zenoh_id,
        const std::span<const std::byte> frame)
    {
        add_peer(result.hosts, result, network::workbench_host_protocol.major, key, std::move(zenoh_id), frame);
    }

    void finish_discovery(discovery_result& result)
    {
        finish_peers(result.worlds);
        finish_peers(result.hosts);
    }

    result<discovery_result>
        discover(network::session& session, const discovery_options& options, const stdexec::inplace_stop_token stop)
    {
        if (!session.is_open())
        {
            return std::unexpected{ network::make_error(
                network::network_error_kind::declaration_failed, "discover: the session is closed") };
        }

        discovery_result found;
        if (session.configuration().mode == network::session_mode::peer &&
            session.configuration().scouting.multicast_enabled)
        {
            if (auto scouted = scout_and_link(session, options, found, stop); !scouted)
            {
                return std::unexpected{ std::move(scouted).error() };
            }
        }

        const auto world_frame = network::encode_message(
            0,
            protocol::world::describe_request{ .protocol_major = network::workbench_world_protocol.major,
                                               .protocol_minor = network::workbench_world_protocol.minor });
        const auto host_frame = network::encode_message(
            0,
            protocol::host::describe_request{ .protocol_major = network::workbench_host_protocol.major,
                                              .protocol_minor = network::workbench_host_protocol.minor });
        if (!world_frame || !host_frame)
        {
            return std::unexpected{ !world_frame ? world_frame.error() : host_frame.error() };
        }

        const auto deadline = steady_clock::now() + options.settle_for;
        std::set<std::string> answered; // Zenoh ids
        while (true)
        {
            // Both at once: each takes a whole describe_timeout when one process doesn't answer
            auto replies = wait_for(
                stdexec::when_all(
                    session.query_all(keys::all_world_describe(), world_frame->clone(), options.describe_timeout),
                    session.query_all(keys::all_host_describe(), host_frame->clone(), options.describe_timeout)),
                stop);
            if (stop.stop_requested())
            {
                return std::unexpected{ stopped_error() };
            }
            if (!replies)
            {
                return std::unexpected{ std::move(replies).error() };
            }
            for (network::query_reply& reply : std::get<0>(*replies))
            {
                answered.insert(reply.zenoh_id);
                add_world(found, reply.key, std::move(reply.zenoh_id), reply.payload.span());
            }
            for (network::query_reply& reply : std::get<1>(*replies))
            {
                answered.insert(reply.zenoh_id);
                add_host(found, reply.key, std::move(reply.zenoh_id), reply.payload.span());
            }

            const auto nodes = session.connected_nodes();
            const bool all_answered =
                std::ranges::all_of(nodes, [&](const std::string& node) { return answered.contains(node); });
            if (all_answered || steady_clock::now() + options.settle_interval >= deadline)
            {
                break;
            }
            std::this_thread::sleep_for(options.settle_interval);
        }

        finish_discovery(found);
        log::get(logger_name)
            ->info("discovery: {} World(s) and {} host(s) found", found.worlds.size(), found.hosts.size());
        for (const std::string& problem : found.problems)
        {
            log::get(logger_name)->warn("discovery: {}", problem);
        }
        return found;
    }
} // namespace avis::workbench::simulation
