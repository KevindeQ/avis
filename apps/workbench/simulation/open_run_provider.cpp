#include "simulation/open_run_provider.h"

#include "simulation/connection_thread.h"

#include "avis/simulation/pause_on_marker.h"
#include "avis/simulation/run_file_hash.h"
#include "avis/simulation/run_files_protocol.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <utility>
#include <vector>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace sim = avis::simulation;

        error refused(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }
    } // namespace

    void open_run_provider::set_run(std::shared_ptr<const sim::run_files> run, std::optional<std::string> refusal)
    {
        const std::scoped_lock lock{ mutex_ };
        run_ = std::move(run);
        refusal_ = std::move(refusal);
    }

    result<network_run_settings> open_run_provider::make_settings(
        const sim::run_files& run, const connection_state& connections, const timeouts limits)
    {
        if (!run.scenario_file.parsed.value)
        {
            return std::unexpected{ refused("the scenario didn't parse") };
        }
        const sim::scenario& scenario = *run.scenario_file.parsed.value;
        if (!connections.world || connections.world->endpoint == nullptr)
        {
            return std::unexpected{ refused("bind a World first (Simulation → Connect)") };
        }
        if (run.hosts.size() != scenario.hosts.size())
        {
            return std::unexpected{ refused("the scenario's hosts weren't all read") };
        }

        network_run_settings settings;
        settings.session_id = connections.session_id;
        settings.peers.world = connections.world->endpoint;
        settings.peers.world_debug_mode = connections.world->description.debug_mode.enabled;
        std::vector<std::uint8_t> debug_modes;
        for (const sim::host_entry& host : scenario.hosts)
        {
            const auto bound = std::ranges::find(connections.hosts, host.id, &bound_host::slot);
            if (bound == connections.hosts.end() || bound->endpoint == nullptr)
            {
                return std::unexpected{ refused(
                    std::format("bind a Driver Host for '{}' first (Simulation → Connect)", host.id)) };
            }
            settings.peers.hosts.push_back(bound->endpoint);
            settings.peers.hosts_debug_mode.push_back(bound->description.debug_mode.enabled);
            debug_modes.push_back(bound->description.debug_mode.enabled ? 1 : 0);
        }

        result<network::protocol::world::load_request> world = sim::to_world_load_request(run, debug_modes);
        if (!world)
        {
            return std::unexpected{ std::move(world.error()) };
        }
        settings.request.world = std::move(*world);

        // The World's reply fills in the rest of each host's load (the coordinator); a stand-in has an entry per host
        network::protocol::world::load_reply stand_in;
        for (const sim::host_entry& host : scenario.hosts)
        {
            stand_in.hosts.push_back({ .host_id = host.id });
        }
        for (std::size_t i = 0; i < run.hosts.size(); ++i)
        {
            result<network::protocol::host::load_request> host =
                sim::to_host_load_request(run, i, stand_in, connections.world->description.world_id);
            if (!host)
            {
                return std::unexpected{ std::move(host.error()) };
            }
            settings.request.hosts.push_back(std::move(*host));

            const sim::loaded_host& files = run.hosts[i];
            if (files.contact_mesh.read)
            {
                settings.mesh_files.emplace(sim::content_hash(files.contact_mesh.bytes), files.contact_mesh.path);
            }
            if (files.display_model && files.display_model->read)
            {
                settings.mesh_files.emplace(sim::content_hash(files.display_model->bytes), files.display_model->path);
            }
        }

        settings.delta_time = scenario.simulation.timestep;
        if (scenario.visualization.pause_on)
        {
            result<sim::pause_set> pause = sim::pause_set::from_strings(*scenario.visualization.pause_on);
            if (!pause)
            {
                return std::unexpected{ refused(std::format("visualization.pause_on: {}", pause.error().message)) };
            }
            settings.pause_on = std::move(*pause);
        }
        for (const sim::plot_settings& plot : scenario.visualization.plots)
        {
            settings.plots.push_back(plot.signals);
        }
        settings.communication_timeout = limits.communication;
        settings.long_step_notice = limits.long_step_notice;
        return settings;
    }

    result<std::unique_ptr<lockstep_run>> open_run_provider::prepare(std::function<void()> wake)
    {
        std::shared_ptr<const sim::run_files> run;
        std::optional<std::string> refusal;
        {
            const std::scoped_lock lock{ mutex_ };
            run = run_;
            refusal = refusal_;
        }
        if (run == nullptr)
        {
            return std::unexpected{ refused("open a run first (File → Open)") };
        }
        if (refusal)
        {
            return std::unexpected{ refused(*refusal) };
        }
        connection_thread* const connections = connections_.load();
        if (connections == nullptr)
        {
            return std::unexpected{ refused("the Workbench has no network connection") };
        }
        const std::shared_ptr<network::session> session = connections->session();
        if (session == nullptr)
        {
            return std::unexpected{ refused("bind a World first (Simulation → Connect)") };
        }
        result<network_run_settings> settings = make_settings(*run, connections->state(), limits_);
        if (!settings)
        {
            return std::unexpected{ std::move(settings.error()) };
        }
        result<std::unique_ptr<network_run>> created =
            network_run::create(*session, std::move(*settings), std::move(wake));
        if (!created)
        {
            return std::unexpected{ std::move(created.error()) };
        }
        return std::unique_ptr<lockstep_run>{ std::move(*created) };
    }
} // namespace avis::workbench::simulation
