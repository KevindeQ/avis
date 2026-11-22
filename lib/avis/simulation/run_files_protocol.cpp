// The mapping between run files and the protocol (docs/design/02-communication.md §5.2–§5.8,
// docs/tasks/15-scenario.md §15.9)

#include "avis/simulation/run_files_protocol.h"

#include "avis/simulation/literals.h"
#include "avis/simulation/random.h"

#include <algorithm>
#include <format>
#include <limits>
#include <string>
#include <utility>
#include <variant>

namespace avis::simulation
{
    namespace protocol = network::protocol;

    namespace
    {
        avis::error refused(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }

        std::vector<std::uint8_t> to_wire(const std::vector<std::byte>& bytes)
        {
            std::vector<std::uint8_t> out(bytes.size());
            std::ranges::transform(
                bytes, out.begin(), [](const std::byte b) { return std::to_integer<std::uint8_t>(b); });
            return out;
        }

        // The schema of a describe entry: empty is an empty schema; one that fails gives its message
        void read_schema(const std::string& text, parameter_schema& schema, std::string& schema_error)
        {
            if (text.find_first_not_of(" \t\r\n") == std::string::npos)
            {
                return;
            }
            result<parameter_schema> parsed = parse_parameter_schema(text);
            if (parsed)
            {
                schema = std::move(*parsed);
            }
            else
            {
                schema_error = parsed.error().message;
            }
        }

        // Enumerations with the same names and order on both sides
        world_capability to_capability(const protocol::world::world_capability c) noexcept
        {
            switch (c)
            {
            case protocol::world::world_capability::recorded_actors:
                return world_capability::recorded_actors;
            case protocol::world::world_capability::stationary_actors:
                return world_capability::stationary_actors;
            case protocol::world::world_capability::semantics:
                return world_capability::semantics;
            case protocol::world::world_capability::textures:
                return world_capability::textures;
            case protocol::world::world_capability::reflectivity:
                return world_capability::reflectivity;
            }
            return world_capability::recorded_actors;
        }

        world_content to_content(const protocol::world_host::world_content c) noexcept
        {
            switch (c)
            {
            case protocol::world_host::world_content::mesh:
                return world_content::mesh;
            case protocol::world_host::world_content::textures:
                return world_content::textures;
            case protocol::world_host::world_content::semantics:
                return world_content::semantics;
            case protocol::world_host::world_content::reflectivity:
                return world_content::reflectivity;
            case protocol::world_host::world_content::actors:
                return world_content::actors;
            }
            return world_content::mesh;
        }

        sensor_kind to_kind(const protocol::world_host::sensor_kind k) noexcept
        {
            switch (k)
            {
            case protocol::world_host::sensor_kind::camera:
                return sensor_kind::camera;
            case protocol::world_host::sensor_kind::lidar:
                return sensor_kind::lidar;
            case protocol::world_host::sensor_kind::gnss_imu:
                return sensor_kind::gnss_imu;
            }
            return sensor_kind::camera;
        }

        pose_binding to_binding(const protocol::world_host::pose_binding b) noexcept
        {
            return b == protocol::world_host::pose_binding::world ? pose_binding::world : pose_binding::vehicle;
        }

        // The first part of a path: "world" of world.spawns[0].at, "host-a" of host-a.sensors[0]
        std::string_view head_of(const std::string_view path) noexcept
        {
            return path.substr(0, std::min(path.find('.'), path.find('[')));
        }

        const path_locations* locations_for(const run_files& run, const std::string_view path)
        {
            const std::string_view head = head_of(path);
            if (head == "world" && run.world_file)
            {
                return &run.world_file->parsed.locations;
            }
            for (const loaded_host& host : run.hosts)
            {
                if (!host.id.empty() && head == host.id)
                {
                    return &host.setup.parsed.locations;
                }
            }
            return &run.scenario_file.parsed.locations;
        }

        diagnostic located(const protocol::diagnostic& d, const run_files& run, std::string path)
        {
            diagnostic out = from_protocol(d);
            out.path = std::move(path);
            out.location = locate(*locations_for(run, out.path), out.path);
            return out;
        }
    } // namespace

    result<protocol::world::load_request>
        to_world_load_request(const run_files& run, const std::span<const std::uint8_t> debug_modes)
    {
        const auto& scenario_value = run.scenario_file.parsed.value;
        if (!scenario_value)
        {
            return std::unexpected{ refused("the scenario didn't parse") };
        }
        if (!run.world_file || !run.world_file->parsed.value)
        {
            return std::unexpected{ refused("the world setup didn't parse") };
        }
        const scenario& s = *scenario_value;
        if (s.hosts.size() > std::size_t{ std::numeric_limits<std::uint8_t>::max() } + 1)
        {
            return std::unexpected{ refused(std::format("{} hosts: a run has at most 256", s.hosts.size())) };
        }

        protocol::world::load_request request;
        request.scenario_name = s.name;
        request.world_setup = run.world_file->text;
        request.timestep_ns = s.simulation.timestep.count();
        request.random_seed = s.simulation.random_seed;
        if (const auto* duration = std::get_if<simulation_duration>(&s.simulation.duration))
        {
            request.duration_ns = duration->count();
        }
        if (const auto* sun = std::get_if<sun_override>(&s.visualization.environment.sun))
        {
            request.sun_override = protocol::world::sun_override{
                .azimuth = static_cast<float>(sun->azimuth.radians()),
                .elevation = static_cast<float>(sun->elevation.radians()),
                .illuminance = static_cast<float>(sun->illuminance),
            };
        }
        request.hosts.reserve(s.hosts.size());
        for (std::size_t i = 0; i < s.hosts.size(); ++i)
        {
            const host_entry& host = s.hosts[i];
            request.hosts.push_back(
                protocol::world::load_host{
                    .host_id = host.id,
                    .host_index = static_cast<std::uint8_t>(i),
                    .spawn = host.spawn,
                    .route = host.route,
                    .visibility_group = host.visibility_group,
                    .debug_mode = i < debug_modes.size() ? debug_modes[i] : std::uint8_t{ 0 },
                });
        }
        return request;
    }

    result<protocol::host::load_request> to_host_load_request(
        const run_files& run,
        const std::size_t host_index,
        const protocol::world::load_reply& reply,
        const std::string_view world_id)
    {
        const auto& scenario_value = run.scenario_file.parsed.value;
        if (!scenario_value)
        {
            return std::unexpected{ refused("the scenario didn't parse") };
        }
        const scenario& s = *scenario_value;
        if (host_index >= s.hosts.size() || host_index >= run.hosts.size() ||
            host_index > std::numeric_limits<std::uint8_t>::max())
        {
            return std::unexpected{ refused(std::format("the run has no host {}", host_index)) };
        }
        const host_entry& entry = s.hosts[host_index];
        const loaded_host& files = run.hosts[host_index];
        if (!files.setup.parsed.value)
        {
            return std::unexpected{ refused(std::format("the host setup of '{}' didn't parse", entry.id)) };
        }
        if (!files.contact_mesh.read || (files.display_model && !files.display_model->read))
        {
            return std::unexpected{ refused(std::format("a vehicle mesh of '{}' wasn't read", entry.id)) };
        }
        const auto loaded = std::ranges::find(reply.hosts, entry.id, &protocol::world::loaded_host::host_id);
        if (loaded == reply.hosts.end())
        {
            return std::unexpected{ refused(std::format("the World's load reply has no host '{}'", entry.id)) };
        }

        protocol::host::load_request request;
        request.host_setup = files.setup.text;
        request.contact_mesh = to_wire(files.contact_mesh.bytes);
        if (files.display_model)
        {
            request.display_model = to_wire(files.display_model->bytes);
        }
        request.world_id = world_id;
        request.host_index = static_cast<std::uint8_t>(host_index);
        request.random_seed = host_seed(s.simulation.random_seed, entry.id);
        request.timestep_ns = s.simulation.timestep.count();
        request.step_count = reply.step_count;
        request.run_frame = reply.run_frame;
        request.vehicle_entity = loaded->vehicle_entity;
        request.initial_state = loaded->initial_state;
        request.route = entry.route;
        if (const auto layers = s.visualization.layers.find(entry.id); layers != s.visualization.layers.end())
        {
            request.enabled_layers = layers->second;
        }
        return request;
    }

    world_catalogue to_world_catalogue(const protocol::world::describe_reply& reply)
    {
        world_catalogue catalogue;
        catalogue.worlds.reserve(reply.worlds.size());
        for (const protocol::world::world_entry& entry : reply.worlds)
        {
            catalogue_world& world = catalogue.worlds.emplace_back();
            world.id = entry.world_id;
            world.name = entry.name;
            if (const result<std::uint64_t> hash = parse_hash(entry.manifest_hash))
            {
                world.manifest_hash = *hash;
            }
            for (const protocol::world::world_capability c : entry.capabilities)
            {
                world.capabilities.push_back(to_capability(c));
            }
            world.routes = entry.routes;
            world.spawns = entry.spawns;
            world.recorded_time = { simulation_duration{ entry.recorded_time.start_ns },
                                    simulation_duration{ entry.recorded_time.end_ns } };
            world.main_drive = entry.main_drive;
        }
        catalogue.sensor_models.reserve(reply.sensor_models.size());
        for (const protocol::world_host::sensor_model_info& info : reply.sensor_models)
        {
            catalogue_sensor_model& model = catalogue.sensor_models.emplace_back();
            model.name = info.name;
            model.version = info.version;
            model.kind = to_kind(info.kind);
            for (const protocol::world_host::pose_binding b : info.pose_bindings)
            {
                model.pose_bindings.push_back(to_binding(b));
            }
            for (const protocol::world_host::world_content c : info.world_content)
            {
                model.world_content.push_back(to_content(c));
            }
            read_schema(info.parameters_schema, model.schema, model.schema_error);
            model.default_rate_hz = info.default_rate_hz;
            model.privileged = info.privileged;
        }
        return catalogue;
    }

    host_catalogue to_host_catalogue(const protocol::host::describe_reply& reply)
    {
        host_catalogue catalogue;
        catalogue.host_id = reply.host_id;
        catalogue.models.reserve(reply.models.size());
        for (const protocol::host::model_info& info : reply.models)
        {
            catalogue_model& model = catalogue.models.emplace_back();
            model.name = info.name;
            model.version = info.version;
            model.description = info.description;
            read_schema(info.parameters_schema, model.schema, model.schema_error);
        }
        return catalogue;
    }

    diagnostic from_protocol(const protocol::diagnostic& d)
    {
        return diagnostic{
            .severity =
                d.severity == protocol::severity::error ? diagnostic_severity::error : diagnostic_severity::warning,
            .path = d.path,
            .message = d.message,
        };
    }

    protocol::diagnostic to_protocol(const diagnostic& d)
    {
        return protocol::diagnostic{
            .severity =
                d.severity == diagnostic_severity::error ? protocol::severity::error : protocol::severity::warning,
            .path = d.path,
            .message = d.message,
        };
    }

    std::vector<diagnostic>
        from_world_diagnostics(const std::span<const protocol::diagnostic> diagnostics, const run_files& run)
    {
        std::vector<diagnostic> out;
        out.reserve(diagnostics.size());
        for (const protocol::diagnostic& d : diagnostics)
        {
            out.push_back(located(d, run, d.path));
        }
        return out;
    }

    std::vector<diagnostic> from_host_diagnostics(
        const std::span<const protocol::diagnostic> diagnostics, const run_files& run, const std::size_t host_index)
    {
        std::string id = "host";
        if (const auto& s = run.scenario_file.parsed.value; s && host_index < s->hosts.size())
        {
            id = s->hosts[host_index].id;
        }
        else if (host_index < run.hosts.size() && !run.hosts[host_index].id.empty())
        {
            id = run.hosts[host_index].id;
        }

        std::vector<diagnostic> out;
        out.reserve(diagnostics.size());
        for (const protocol::diagnostic& d : diagnostics)
        {
            std::string path = d.path;
            if (head_of(path) == "host")
            {
                path.replace(0, 4, id);
            }
            out.push_back(located(d, run, std::move(path)));
        }
        return out;
    }
} // namespace avis::simulation
