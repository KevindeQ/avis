#include "simulation/session_binding.h"

#include "simulation/wait_for.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/protocol/connection.h"

#include <exec/async_scope.hpp>
#include <stdexec/execution.hpp>

#include <algorithm>
#include <format>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace protocol = network::protocol;

        constexpr const char* logger_name = "workbench";

        error refused(std::string message)
        {
            return network::make_error(network::network_error_kind::connect_failed, std::move(message));
        }

        // The peer to bind, or why it can't be. `kind`: "World" or "host".
        template<typename Peer>
        result<const Peer*>
            find_peer(const std::vector<Peer>& peers, const std::string_view kind, const std::string_view id)
        {
            const auto found = std::ranges::find_if(peers, [&](const Peer& peer) { return peer.id() == id; });
            if (found == peers.end())
            {
                return std::unexpected{ refused(std::format("no {} '{}' was found", kind, id)) };
            }
            if (found->conflict)
            {
                return std::unexpected{ refused(
                    std::format("several {}s have the id '{}': restart all but one under another id", kind, id)) };
            }
            if (!found->compatible)
            {
                return std::unexpected{ refused(
                    std::format(
                        "the {} '{}' speaks protocol {}.{}, another major version than this Workbench",
                        kind,
                        id,
                        found->description.protocol_major,
                        found->description.protocol_minor)) };
            }
            return &*found;
        }

        // The error of a connect reply that isn't ok
        error connect_error(
            const std::string_view kind,
            const std::string_view id,
            const protocol::connect_status status,
            const std::string_view session_or_id)
        {
            if (status == protocol::connect_status::version_mismatch)
            {
                return refused(std::format("the {} '{}' doesn't speak this Workbench's protocol version", kind, id));
            }
            return refused(
                std::format(
                    "the {} '{}' is busy{}",
                    kind,
                    id,
                    session_or_id.empty() ? std::string{ ": it's bound to another Workbench" } :
                                            std::format(": it's bound as '{}'", session_or_id)));
        }

        std::string api_text(const std::uint16_t major, const std::uint16_t minor)
        {
            return std::format("{}.{}", major, minor);
        }
    } // namespace

    session_binding::session_binding(std::string session_id, endpoint_factory endpoints, last_binding last) :
        session_id_{ std::move(session_id) },
        endpoints_{ std::move(endpoints) },
        last_{ std::move(last) }
    {}

    std::vector<std::string> session_binding::set_peers(discovery_result peers)
    {
        peers_ = std::move(peers);

        // Whether the process bound here is still bound to this session, and its description now
        const auto refresh = [this](const auto& found, auto& bound)
        {
            bool answered = false;
            for (const auto& peer : found)
            {
                if (peer.id() != bound.endpoint->id())
                {
                    continue;
                }
                answered = true;
                if (peer.zenoh_id == bound.zenoh_id && peer.description.binding.session_id == session_id_)
                {
                    bound.description = peer.description;
                    return true;
                }
            }
            return !answered;
        };

        std::vector<std::string> dropped;
        if (world_ && !refresh(peers_.worlds, *world_))
        {
            dropped.push_back(std::format("the World '{}' is no longer bound to this session", world_->endpoint->id()));
            world_.reset();
        }
        std::erase_if(
            hosts_,
            [&](bound_host& bound)
            {
                if (refresh(peers_.hosts, bound))
                {
                    return false;
                }
                dropped.push_back(
                    std::format(
                        "the host '{}' ('{}' in the scenario) is no longer bound to this session",
                        bound.endpoint->id(),
                        bound.slot));
                return true;
            });
        return dropped;
    }

    result<void> session_binding::bind_world(const std::string_view world_id, std::vector<std::string>* const notes)
    {
        if (auto checked = check_stopped(); !checked)
        {
            return checked;
        }
        const auto peer = find_peer(peers_.worlds, "World", world_id);
        if (!peer)
        {
            return std::unexpected{ peer.error() };
        }
        if (world_ && world_->endpoint->id() == world_id)
        {
            return {};
        }
        auto endpoint = endpoints_.world(std::string{ world_id });
        if (!endpoint)
        {
            return std::unexpected{ std::move(endpoint).error() };
        }
        disconnect_world();

        auto reply = wait_for((*endpoint)->connect(), stop_);
        if (!reply)
        {
            return std::unexpected{ std::move(reply).error() };
        }
        if (reply->status != protocol::connect_status::ok)
        {
            return std::unexpected{ connect_error("World", world_id, reply->status, {}) };
        }
        world_ = bound_world{ .zenoh_id = (*peer)->zenoh_id,
                              .description = (*peer)->description,
                              .endpoint = std::move(*endpoint) };
        set_peer_binding(peers_.worlds, world_id, world_->zenoh_id, true);
        last_.world = world_id;
        log::get(logger_name)->info("bound the World '{}' to session {}", world_id, session_id_);

        for (auto bound = hosts_.begin(); bound != hosts_.end();)
        {
            const protocol::host::describe_reply& host = bound->description;
            if (host.world_host_api_major == world_->description.world_host_api_major)
            {
                ++bound;
                continue;
            }
            if (notes != nullptr)
            {
                notes->push_back(
                    std::format(
                        "disconnected the host '{}': it speaks World–host API {}, the World '{}' {}",
                        host.host_id,
                        api_text(host.world_host_api_major, host.world_host_api_minor),
                        world_id,
                        api_text(world_->description.world_host_api_major, world_->description.world_host_api_minor)));
            }
            const auto index = bound - hosts_.begin();
            disconnect_host(bound);
            bound = hosts_.begin() + index;
        }
        return {};
    }

    result<void> session_binding::unbind_world()
    {
        if (auto checked = check_stopped(); !checked)
        {
            return checked;
        }
        disconnect_world();
        return {};
    }

    result<void> session_binding::bind_host(const std::string_view slot, const std::string_view host_id)
    {
        if (auto checked = check_stopped(); !checked)
        {
            return checked;
        }
        if (!std::ranges::contains(scenario_hosts_, slot))
        {
            return std::unexpected{ refused(std::format("the open scenario has no host '{}'", slot)) };
        }
        const auto peer = find_peer(peers_.hosts, "host", host_id);
        if (!peer)
        {
            return std::unexpected{ peer.error() };
        }
        const protocol::host::describe_reply& host = (*peer)->description;
        if (world_ && host.world_host_api_major != world_->description.world_host_api_major)
        {
            return std::unexpected{ refused(
                std::format(
                    "the host '{}' speaks World–host API {}, the World '{}' {}",
                    host_id,
                    api_text(host.world_host_api_major, host.world_host_api_minor),
                    world_->endpoint->id(),
                    api_text(world_->description.world_host_api_major, world_->description.world_host_api_minor))) };
        }

        if (const auto there = find_slot(slot); there != hosts_.end())
        {
            if (there->endpoint->id() == host_id)
            {
                return {};
            }
            disconnect_host(there);
        }
        // Bound in another slot: it moves
        const auto elsewhere =
            std::ranges::find_if(hosts_, [&](const bound_host& bound) { return bound.endpoint->id() == host_id; });
        if (elsewhere != hosts_.end())
        {
            disconnect_host(elsewhere);
        }
        return connect_host(slot, host_id);
    }

    result<void> session_binding::unbind_host(const std::string_view slot)
    {
        if (auto checked = check_stopped(); !checked)
        {
            return checked;
        }
        if (const auto bound = find_slot(slot); bound != hosts_.end())
        {
            disconnect_host(bound);
        }
        return {};
    }

    result<std::vector<std::string>> session_binding::set_scenario_hosts(std::vector<std::string> host_ids)
    {
        if (auto checked = check_stopped(); !checked)
        {
            return std::unexpected{ std::move(checked).error() };
        }
        const std::vector<std::string> previous = std::exchange(scenario_hosts_, std::move(host_ids));

        // The hosts whose slot is gone, with the position it had
        struct displaced_host
        {
            std::string id;
            std::size_t position = 0;
        };

        std::vector<displaced_host> displaced;
        for (auto bound = hosts_.begin(); bound != hosts_.end();)
        {
            if (std::ranges::contains(scenario_hosts_, bound->slot))
            {
                ++bound;
                continue;
            }
            displaced.push_back(
                { .id = bound->endpoint->id(),
                  .position = static_cast<std::size_t>(std::ranges::find(previous, bound->slot) - previous.begin()) });
            const auto index = bound - hosts_.begin();
            disconnect_host(bound);
            bound = hosts_.begin() + index;
        }

        std::vector<std::string> problems;
        const auto take_slot = [&](const std::string& slot, const std::vector<displaced_host>::iterator host)
        {
            const std::string id = host->id;
            displaced.erase(host);
            if (auto connected = connect_host(slot, id); !connected)
            {
                problems.push_back(connected.error().message);
            }
        };
        const auto fill = [&](const auto& matches)
        {
            for (std::size_t position = 0; position < scenario_hosts_.size(); ++position)
            {
                const std::string& slot = scenario_hosts_[position];
                if (find_slot(slot) != hosts_.end())
                {
                    continue;
                }
                const auto host = std::ranges::find_if(
                    displaced, [&](const displaced_host& candidate) { return matches(candidate, slot, position); });
                if (host != displaced.end())
                {
                    take_slot(slot, host);
                }
            }
        };
        fill(
            [this](const displaced_host& host, const std::string& slot, std::size_t)
            {
                const auto last = last_.hosts.find(slot);
                return last != last_.hosts.end() && last->second == host.id;
            });
        fill([](const displaced_host& host, const std::string&, const std::size_t position)
             { return host.position == position; });
        fill([](const displaced_host&, const std::string&, std::size_t) { return true; });

        sort_hosts();
        return problems;
    }

    std::vector<std::string> session_binding::bind_last_used()
    {
        std::vector<std::string> problems;
        const auto available = [](const auto& peers, const std::string& id)
        {
            return std::ranges::any_of(
                peers,
                [&](const auto& peer)
                {
                    return peer.id() == id && peer.compatible && !peer.conflict &&
                           peer.description.binding.state == protocol::binding_state::unbound;
                });
        };
        if (!world_ && !last_.world.empty() && available(peers_.worlds, last_.world))
        {
            if (auto bound = bind_world(last_.world, &problems); !bound)
            {
                problems.push_back(bound.error().message);
            }
        }
        for (const std::string& slot : scenario_hosts_)
        {
            const auto last = last_.hosts.find(slot);
            if (last == last_.hosts.end() || find_slot(slot) != hosts_.end() || !available(peers_.hosts, last->second))
            {
                continue;
            }
            const std::string host_id = last->second; // binding changes the map
            if (auto bound = bind_host(slot, host_id); !bound)
            {
                problems.push_back(bound.error().message);
            }
        }
        return problems;
    }

    bool session_binding::wants_last_used() const noexcept
    {
        return (!world_ && !last_.world.empty()) ||
               std::ranges::any_of(
                   scenario_hosts_,
                   [this](const std::string& slot)
                   {
                       return last_.hosts.contains(slot) &&
                              std::ranges::find(hosts_, slot, &bound_host::slot) == hosts_.end();
                   });
    }

    void session_binding::disconnect_all(const std::chrono::milliseconds timeout)
    {
        // All at once, so one that doesn't answer costs its timeout only once
        exec::async_scope scope;
        const auto start = [&](auto endpoint)
        {
            scope.spawn(
                endpoint->disconnect(timeout) | stdexec::then([endpoint](const auto&) noexcept {}) |
                stdexec::upon_error(
                    [endpoint](const error& failure) noexcept
                    {
                        log::get(logger_name)->warn("disconnecting '{}' failed: {}", endpoint->id(), failure.message);
                    }));
        };
        for (const bound_host& bound : hosts_)
        {
            start(bound.endpoint);
        }
        if (world_)
        {
            start(world_->endpoint);
        }
        threading::sync_wait(scope.on_empty());
        hosts_.clear();
        world_.reset();
    }

    std::vector<bound_host>::iterator session_binding::find_slot(const std::string_view slot)
    {
        return std::ranges::find(hosts_, slot, &bound_host::slot);
    }

    result<void> session_binding::check_stopped() const
    {
        if (!simulation_stopped_)
        {
            return std::unexpected{ refused("connections can only change while the simulation is stopped") };
        }
        return {};
    }

    // The slot is free and the host unbound
    result<void> session_binding::connect_host(const std::string_view slot, const std::string_view host_id)
    {
        const auto peer = find_peer(peers_.hosts, "host", host_id);
        if (!peer)
        {
            return std::unexpected{ peer.error() };
        }
        auto endpoint = endpoints_.host(std::string{ host_id }, std::string{ slot });
        if (!endpoint)
        {
            return std::unexpected{ std::move(endpoint).error() };
        }
        auto reply = wait_for((*endpoint)->connect(), stop_);
        if (!reply)
        {
            return std::unexpected{ std::move(reply).error() };
        }
        if (reply->status != protocol::connect_status::ok)
        {
            return std::unexpected{ connect_error("host", host_id, reply->status, reply->id) };
        }
        hosts_.push_back(
            { .slot = std::string{ slot },
              .zenoh_id = (*peer)->zenoh_id,
              .description = (*peer)->description,
              .endpoint = std::move(*endpoint) });
        set_peer_binding(peers_.hosts, host_id, (*peer)->zenoh_id, true);
        last_.hosts.insert_or_assign(std::string{ slot }, std::string{ host_id });
        log::get(logger_name)->info("bound the host '{}' to session {} as '{}'", host_id, session_id_, slot);
        sort_hosts();
        return {};
    }

    void session_binding::disconnect_world()
    {
        if (!world_)
        {
            return;
        }
        // A World that doesn't answer is let go: it unbinds when it loses the Workbench (02 §3)
        const std::string id = world_->endpoint->id();
        if (auto reply = wait_for(world_->endpoint->disconnect(), stop_); !reply)
        {
            log::get(logger_name)->warn("disconnecting the World '{}' failed: {}", id, reply.error().message);
        }
        else
        {
            log::get(logger_name)->info("disconnected the World '{}'", id);
            set_peer_binding(peers_.worlds, id, world_->zenoh_id, false);
        }
        world_.reset();
    }

    void session_binding::disconnect_host(const std::vector<bound_host>::iterator bound)
    {
        const std::string id = bound->endpoint->id();
        if (auto reply = wait_for(bound->endpoint->disconnect(), stop_); !reply)
        {
            log::get(logger_name)->warn("disconnecting the host '{}' failed: {}", id, reply.error().message);
        }
        else
        {
            log::get(logger_name)->info("disconnected the host '{}' ('{}')", id, bound->slot);
            set_peer_binding(peers_.hosts, id, bound->zenoh_id, false);
        }
        hosts_.erase(bound);
    }

    void session_binding::sort_hosts()
    {
        std::ranges::stable_sort(
            hosts_,
            {},
            [this](const bound_host& bound)
            { return std::ranges::find(scenario_hosts_, bound.slot) - scenario_hosts_.begin(); });
    }

    template<typename Peers>
    void session_binding::set_peer_binding(
        Peers& peers, const std::string_view id, const std::string_view zenoh_id, const bool bound)
    {
        for (auto& peer : peers)
        {
            if (peer.id() == id && peer.zenoh_id == zenoh_id)
            {
                peer.description.binding =
                    bound ? protocol::binding{ .state = protocol::binding_state::bound, .session_id = session_id_ } :
                            protocol::binding{};
            }
        }
    }
} // namespace avis::workbench::simulation
