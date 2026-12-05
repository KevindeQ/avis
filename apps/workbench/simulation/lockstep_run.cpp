#include "simulation/lockstep_run.h"

#include "avis/network/error.h"

#include <format>
#include <utility>

namespace avis::workbench::simulation
{
    result<std::unique_ptr<network_run>>
        network_run::create(network::session& session, network_run_settings settings, std::function<void()> wake)
    {
        std::unique_ptr<network_run> run{ new network_run{ std::move(settings) } };
        network_run* const self = run.get();
        const auto activity = [self]
        {
            if (lockstep_coordinator* coordinator = self->activity_.load(std::memory_order_acquire))
            {
                coordinator->note_activity();
            }
        };

        std::vector<std::string> host_ids;
        for (const auto& host : run->settings_.peers.hosts)
        {
            host_ids.push_back(host->as_host_id());
        }
        const std::string world_id = run->settings_.peers.world->id();

        run->observer_ = std::make_unique<sensor_observer>(
            &session,
            host_ids,
            sensor_observer_options{ .arrived = activity, .committed = run->settings_.sample_committed });
        auto stream = scene_stream::subscribe(
            session,
            run->settings_.session_id,
            world_id,
            host_ids,
            { .communication_timeout = run->settings_.communication_timeout,
              .arrived = activity,
              .condition = run->observer_.get() });
        if (!stream)
        {
            return std::unexpected{ std::move(stream).error() };
        }
        run->stream_ = std::move(*stream);
        run->coordinator_ = std::make_unique<lockstep_coordinator>(
            run->settings_.peers,
            run->stream_.get(),
            lockstep_options{ .communication_timeout = run->settings_.communication_timeout,
                              .long_step_notice = run->settings_.long_step_notice,
                              .wake = wake });
        run->wake_ = std::move(wake);
        run->activity_.store(run->coordinator_.get(), std::memory_order_release);

        auto watches =
            lockstep_watches::declare(session, run->settings_.session_id, world_id, host_ids, *run->coordinator_);
        if (!watches)
        {
            return std::unexpected{ std::move(watches).error() };
        }
        run->watches_ = std::move(*watches);

        auto logs = remote_logs::subscribe(session, run->settings_.session_id, world_id, host_ids, run->wake_);
        if (!logs)
        {
            return std::unexpected{ std::move(logs).error() };
        }
        run->logs_ = std::move(*logs);
        return run;
    }

    network_run::~network_run()
    {
        // The handlers that reach the coordinator go before it does
        logs_.reset();
        watches_.reset();
        activity_.store(nullptr, std::memory_order_release);
        stream_.reset();
        observer_.reset();
    }

    result<void> network_run::load(const clock::time_point now)
    {
        return coordinator_->load(settings_.request, now);
    }

    result<void> network_run::step(const network::protocol::world::step_request& request, const clock::time_point now)
    {
        return coordinator_->step(request, now);
    }

    void network_run::unload(const clock::time_point now)
    {
        coordinator_->unload(now);
    }

    std::vector<host_layers> network_run::layers() const
    {
        std::vector<host_layers> layers;
        const run_request& request = settings_.request;
        for (std::size_t i = 0; i < request.hosts.size() && i < request.world.hosts.size(); ++i)
        {
            layers.push_back({ .host = request.world.hosts[i].host_id, .layers = request.hosts[i].enabled_layers });
        }
        return layers;
    }

    result<void> network_run::set_layers(const std::string_view host, std::vector<std::string> enabled)
    {
        run_request& request = settings_.request;
        for (std::size_t i = 0; i < request.hosts.size() && i < request.world.hosts.size(); ++i)
        {
            if (request.world.hosts[i].host_id == host)
            {
                request.hosts[i].enabled_layers = enabled; // a reload loads them
                return coordinator_->set_layers(i, std::move(enabled));
            }
        }
        return std::unexpected{ network::make_error(
            network::protocol_error_kind::invalid_value, std::format("'{}' isn't one of the run's hosts", host)) };
    }

    std::vector<lockstep_event> network_run::update(const clock::time_point now)
    {
        return coordinator_->update(now);
    }

    std::optional<network_run::clock::time_point> network_run::next_due() const
    {
        return coordinator_->next_due();
    }

    std::vector<process_state> network_run::statuses(const clock::time_point now) const
    {
        return coordinator_->statuses(now);
    }

    std::string network_run::long_step_text(const clock::time_point now) const
    {
        return coordinator_->long_step_text(now);
    }

    result<std::vector<stream_message>> network_run::take(const network::protocol::world::step_result& result)
    {
        return stream_->take(result);
    }

    std::vector<remote_log> network_run::take_logs()
    {
        return logs_ ? logs_->take() : std::vector<remote_log>{};
    }

    std::vector<remote_telemetry> network_run::take_telemetry()
    {
        return logs_ ? logs_->take_telemetry() : std::vector<remote_telemetry>{};
    }
} // namespace avis::workbench::simulation
