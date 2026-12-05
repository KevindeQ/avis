#include "simulation/connection_thread.h"

#include "avis/log.h"
#include "avis/network/key_expressions.h"
#include "avis/threading/thread_options.h"
#include "avis/threading/thread_pool.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <iterator>
#include <thread>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace keys = network::keys;

        constexpr const char* logger_name = "workbench";

        void append(std::vector<std::string>& messages, std::vector<std::string> more)
        {
            messages.insert(messages.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
        }
    } // namespace

    connection_thread::connection_thread(connection_settings settings, changed_callback changed) :
        settings_{ std::move(settings) },
        changed_{ std::move(changed) }
    {
        const std::string session_id = keys::generate_session_id();
        binding_.emplace(
            session_id,
            session_binding::endpoint_factory{
                .world =
                    [this, session_id](const std::string& world_id)
                {
                    return make_world_endpoint(
                        *session_,
                        { .session_id = session_id, .workbench_version = settings_.workbench_version },
                        world_id);
                },
                .host =
                    [this, session_id](const std::string& host_id, const std::string& as_host_id)
                {
                    return make_host_endpoint(
                        *session_,
                        { .session_id = session_id, .workbench_version = settings_.workbench_version },
                        host_id,
                        as_host_id);
                } },
            settings_.last_used);
        binding_->set_stop_token(stop_.get_token());
        state_.session_id = session_id;
        state_.last_used = settings_.last_used;
    }

    result<std::unique_ptr<connection_thread>>
        connection_thread::start(threading::thread_pool& pool, connection_settings settings, changed_callback changed)
    {
        std::unique_ptr<connection_thread> made{ new connection_thread{ std::move(settings), std::move(changed) } };
        connection_thread* const self = made.get();
        if (self->settings_.bind_at_start && self->binding_->wants_last_used())
        {
            self->post(
                [self]
                {
                    if (self->search())
                    {
                        append(self->messages_, self->binding_->bind_last_used());
                    }
                });
        }

        threading::thread_options options;
        options.on_exit = [](const std::optional<error>& failure)
        {
            if (failure)
            {
                log::get(logger_name)->critical("the connection thread stopped with an error: {}", *failure);
            }
        };
        auto started =
            pool.start("connections", [self](const std::stop_token& stop) { self->run(stop); }, std::move(options));
        if (!started)
        {
            return std::unexpected{ std::move(started).error() };
        }
        made->thread_ = std::move(*started);
        return made;
    }

    connection_thread::~connection_thread()
    {
        stop_.request_stop(); // the request that runs
        thread_ = {}; // the thread handle stops and joins
    }

    void connection_thread::refresh()
    {
        post([this] { search(); });
    }

    void connection_thread::set_scenario_hosts(std::vector<std::string> host_ids)
    {
        post(
            [this, host_ids = std::move(host_ids)]() mutable
            {
                auto problems = binding_->set_scenario_hosts(std::move(host_ids));
                if (!problems)
                {
                    messages_.push_back(std::move(problems).error().message);
                    return;
                }
                append(messages_, std::move(*problems));
                if (binding_->wants_last_used() && (searched_ || search()))
                {
                    append(messages_, binding_->bind_last_used());
                }
            });
    }

    void connection_thread::connect(std::string world_id, std::map<std::string, std::string> hosts_by_slot)
    {
        post(
            [this, world_id = std::move(world_id), hosts = std::move(hosts_by_slot)]
            {
                const auto note = [this](const result<void>& outcome)
                {
                    if (!outcome)
                    {
                        messages_.push_back(outcome.error().message);
                    }
                };
                note(world_id.empty() ? binding_->unbind_world() : binding_->bind_world(world_id, &messages_));
                // The slots that get none first, so a host can move to another slot
                for (const auto& [slot, host_id] : hosts)
                {
                    if (host_id.empty())
                    {
                        note(binding_->unbind_host(slot));
                    }
                }
                for (const auto& [slot, host_id] : hosts)
                {
                    if (!host_id.empty())
                    {
                        note(binding_->bind_host(slot, host_id));
                    }
                }
            });
    }

    void connection_thread::bind_local(
        std::string world_id,
        std::string slot,
        std::string host_id,
        const std::chrono::milliseconds timeout,
        std::function<void(bool bound)> done)
    {
        post(
            [this,
             world_id = std::move(world_id),
             slot = std::move(slot),
             host_id = std::move(host_id),
             timeout,
             done = std::move(done)]
            {
                const auto world_peer = [&]() -> const discovered_world*
                {
                    const auto found = std::ranges::find_if(
                        binding_->peers().worlds,
                        [&](const discovered_world& peer) { return peer.description.world_id == world_id; });
                    return found == binding_->peers().worlds.end() ? nullptr : &*found;
                };
                const auto host_peer = [&]() -> const discovered_host*
                {
                    const auto found = std::ranges::find_if(
                        binding_->peers().hosts,
                        [&](const discovered_host& peer) { return peer.description.host_id == host_id; });
                    return found == binding_->peers().hosts.end() ? nullptr : &*found;
                };

                // Their liveliness tokens appear once they're up: search until both are found
                const auto deadline = std::chrono::steady_clock::now() + timeout;
                bool found = false;
                while (!stop_.stop_requested())
                {
                    if (search() && (world_id.empty() || world_peer() != nullptr) &&
                        (host_id.empty() || host_peer() != nullptr))
                    {
                        found = true;
                        break;
                    }
                    if (std::chrono::steady_clock::now() >= deadline)
                    {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{ 200 });
                }
                if (!found)
                {
                    messages_.push_back(
                        std::format(
                            "the local processes weren't found within {} ms{}{}",
                            timeout.count(),
                            world_id.empty() ? "" : std::format(" (World '{}')", world_id),
                            host_id.empty() ? "" : std::format(" (host '{}')", host_id)));
                    if (done)
                    {
                        done(false);
                    }
                    return;
                }

                bool bound = true;
                const auto note = [&](const result<void>& outcome)
                {
                    if (!outcome)
                    {
                        bound = false;
                        messages_.push_back(outcome.error().message);
                    }
                };
                if (!world_id.empty())
                {
                    const std::optional<bound_world>& current = binding_->world();
                    if (current && current->endpoint->id() == world_id && current->zenoh_id != world_peer()->zenoh_id)
                    {
                        note(binding_->unbind_world());
                    }
                    note(binding_->bind_world(world_id, &messages_));
                }
                if (!host_id.empty())
                {
                    const std::vector<bound_host>& hosts = binding_->hosts();
                    const auto current = std::ranges::find(hosts, slot, &bound_host::slot);
                    if (current != hosts.end() && current->endpoint->id() == host_id &&
                        current->zenoh_id != host_peer()->zenoh_id)
                    {
                        note(binding_->unbind_host(slot));
                    }
                    note(binding_->bind_host(slot, host_id));
                }
                if (done)
                {
                    done(bound);
                }
            });
    }

    void connection_thread::set_simulation_stopped(const bool stopped)
    {
        post([this, stopped] { binding_->set_simulation_stopped(stopped); });
    }

    connection_state connection_thread::state() const
    {
        const std::scoped_lock lock{ mutex_ };
        return state_;
    }

    std::shared_ptr<network::session> connection_thread::session() const
    {
        const std::scoped_lock lock{ mutex_ };
        return shared_session_;
    }

    void connection_thread::post(command work)
    {
        commands_.push(std::move(work));
    }

    void connection_thread::run(const std::stop_token& stop)
    {
        std::vector<command> commands;
        while (commands_.wait_and_drain(commands, std::chrono::steady_clock::now() + std::chrono::hours{ 1 }, stop))
        {
            for (command& work : commands)
            {
                if (stop.stop_requested())
                {
                    break;
                }
                messages_.clear();
                publish(true);
                work();
                for (const std::string& message : messages_)
                {
                    log::get(logger_name)->warn("connections: {}", message);
                }
                publish(false);
            }
        }

        // The disconnects' own requests aren't stopped: they end with their timeout
        binding_->disconnect_all(settings_.exit_timeout);
        token_.reset();
        if (session_)
        {
            session_->close();
        }
    }

    result<void> connection_thread::open_session()
    {
        if (session_)
        {
            return {};
        }
        auto opened = network::session::open(settings_.network);
        if (!opened)
        {
            return std::unexpected{ std::move(opened).error() };
        }
        // Worlds and hosts unbind when it disappears (02 §3), so it's there before the first connect
        const auto key = keys::workbench_liveliness(binding_->session_id());
        auto token = key ? opened->declare_liveliness(*key) : std::unexpected{ key.error() };
        if (!token)
        {
            return std::unexpected{ std::move(token).error() };
        }
        token_.emplace(std::move(*token));
        session_ = std::make_shared<network::session>(std::move(*opened));
        log::get(logger_name)
            ->info(
                "the network session is open (Zenoh id {}, session {})", session_->zenoh_id(), binding_->session_id());
        const std::scoped_lock lock{ mutex_ };
        shared_session_ = session_;
        return {};
    }

    bool connection_thread::search()
    {
        if (auto opened = open_session(); !opened)
        {
            messages_.push_back(std::format("the network isn't available: {}", opened.error().message));
            return false;
        }
        auto found = discover(*session_, settings_.discovery, stop_.get_token());
        if (!found)
        {
            messages_.push_back(std::move(found).error().message);
            return false;
        }
        searched_ = true;
        append(messages_, binding_->set_peers(std::move(*found)));
        return true;
    }

    void connection_thread::publish(const bool busy)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            state_.busy = busy;
            state_.searched = searched_;
            state_.peers = binding_->peers();
            state_.scenario_hosts = binding_->scenario_hosts();
            state_.world = binding_->world();
            state_.hosts = binding_->hosts();
            state_.last_used = binding_->last_used();
            if (!busy)
            {
                state_.messages = messages_;
            }
        }
        if (changed_)
        {
            changed_();
        }
    }
} // namespace avis::workbench::simulation
