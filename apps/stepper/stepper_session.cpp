#include "stepper/stepper_session.h"

#include "avis/log.h"
#include "avis/runtime.h"

#include <algorithm>
#include <format>
#include <thread>
#include <utility>

namespace avis::stepper
{
    namespace
    {
        namespace wsim = workbench::simulation;

        constexpr const char* logger_name = "stepper";
        constexpr std::chrono::milliseconds search_interval{ 500 };

        error not_bound(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }

        template<typename Peers>
        auto find_peer(const Peers& peers, const std::string& id)
        {
            return std::ranges::find_if(
                peers, [&](const auto& peer) { return peer.id() == id && peer.compatible && !peer.conflict; });
        }

        std::string joined(const std::vector<std::string>& lines)
        {
            std::string text;
            for (const std::string& line : lines)
            {
                text += text.empty() ? "" : "; ";
                text += line;
            }
            return text;
        }
    } // namespace

    result<std::unique_ptr<stepper_session>> stepper_session::open(network::session_configuration network)
    {
        std::unique_ptr<stepper_session> session{ new stepper_session{} };
        stepper_session* const self = session.get();
        auto started = wsim::connection_thread::start(
            runtime::thread_pool(),
            { .network = std::move(network), .workbench_version = "stepper", .bind_at_start = false },
            [self]
            {
                {
                    const std::scoped_lock lock{ self->mutex_ };
                    ++self->changes_;
                }
                self->changed_.notify_all();
            });
        if (!started)
        {
            return std::unexpected{ std::move(started).error() };
        }
        session->connections_ = std::move(*started);
        return session;
    }

    stepper_session::~stepper_session()
    {
        connections_.reset(); // disconnects, then closes the session, before the callback's object goes
    }

    std::shared_ptr<network::session> stepper_session::session() const
    {
        return connections_->session();
    }

    bool stepper_session::wait_idle(const std::uint64_t changes, const std::chrono::steady_clock::time_point deadline)
    {
        std::unique_lock lock{ mutex_ };
        while (true)
        {
            // Counted before the state is read: a change that comes while it's read (the command's last, which
            // clears busy) then ends the wait below instead of being the one it waits past
            const std::uint64_t seen = changes_;
            if (seen > changes)
            {
                lock.unlock();
                const bool busy = connections_->state().busy;
                lock.lock();
                if (!busy)
                {
                    return true;
                }
            }
            if (!changed_.wait_until(lock, deadline, [&] { return changes_ != seen; }))
            {
                return false;
            }
        }
    }

    result<wsim::connection_state> stepper_session::bind(const binding_request& request)
    {
        const auto deadline = std::chrono::steady_clock::now() + request.timeout;
        const auto process_of = [&](const std::string& slot)
        {
            const auto found = request.processes.find(slot);
            return found != request.processes.end() ? found->second : slot;
        };
        const auto changes = [&]
        {
            const std::scoped_lock lock{ mutex_ };
            return changes_;
        };

        std::uint64_t before = changes();
        connections_->set_scenario_hosts(request.scenario_hosts);
        wait_idle(before, deadline);

        // Scouts until everything is found
        std::string world_id;
        std::vector<std::string> missing;
        while (true)
        {
            before = changes();
            connections_->refresh();
            if (!wait_idle(before, deadline))
            {
                break;
            }
            const wsim::connection_state state = connections_->state();
            missing.clear();
            if (request.world)
            {
                if (find_peer(state.peers.worlds, *request.world) == state.peers.worlds.end())
                {
                    missing.push_back(std::format("the World '{}'", *request.world));
                }
                world_id = *request.world;
            }
            else if (state.peers.worlds.size() > 1)
            {
                std::string ids;
                for (const auto& found : state.peers.worlds)
                {
                    ids += std::format("{}'{}'", ids.empty() ? "" : ", ", found.id());
                }
                return std::unexpected{ not_bound(
                    std::format("several Worlds were found ({}): name one with --world", ids)) };
            }
            else if (state.peers.worlds.empty() || !state.peers.worlds.front().compatible)
            {
                missing.push_back("a World");
            }
            else
            {
                world_id = state.peers.worlds.front().id();
            }
            for (const std::string& slot : request.scenario_hosts)
            {
                const std::string process = process_of(slot);
                if (find_peer(state.peers.hosts, process) == state.peers.hosts.end())
                {
                    missing.push_back(std::format("the host '{}' for {}", process, slot));
                }
            }
            if (missing.empty())
            {
                break;
            }
            log::get(logger_name)->debug("stepper: still looking for {}", joined(missing));
            std::this_thread::sleep_until(std::min(deadline, std::chrono::steady_clock::now() + search_interval));
            if (std::chrono::steady_clock::now() >= deadline)
            {
                break;
            }
        }
        if (!missing.empty() || world_id.empty())
        {
            const wsim::connection_state state = connections_->state();
            std::string text =
                std::format("not found within {} s: {}", request.timeout.count() / 1000, joined(missing));
            if (!state.peers.problems.empty())
            {
                text += std::format(" ({})", joined(state.peers.problems));
            }
            return std::unexpected{ not_bound(std::move(text)) };
        }

        // Binds them like the Connect dialog
        std::map<std::string, std::string> hosts;
        for (const std::string& slot : request.scenario_hosts)
        {
            hosts.emplace(slot, process_of(slot));
        }
        before = changes();
        connections_->connect(world_id, std::move(hosts));
        wait_idle(before, deadline + request.timeout);
        wsim::connection_state state = connections_->state();
        std::vector<std::string> unbound;
        if (!state.world || state.world->description.world_id != world_id)
        {
            unbound.push_back(std::format("the World '{}'", world_id));
        }
        for (const std::string& slot : request.scenario_hosts)
        {
            if (std::ranges::find(state.hosts, slot, &wsim::bound_host::slot) == state.hosts.end())
            {
                unbound.push_back(std::format("the host for {}", slot));
            }
        }
        if (!unbound.empty())
        {
            std::string text = std::format("couldn't bind {}", joined(unbound));
            if (!state.messages.empty())
            {
                text += std::format(": {}", joined(state.messages));
            }
            return std::unexpected{ not_bound(std::move(text)) };
        }
        return state;
    }
} // namespace avis::stepper
