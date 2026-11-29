// Local validation of a run (docs/design/04-scenario-and-dataset.md §2.5, docs/tasks/15-scenario.md §15.5)

#include "avis/simulation/run_files_validation.h"

#include "avis/simulation/literals.h"
#include "avis/simulation/pause_on_marker.h"
#include "avis/simulation/step_pacer.h"
#include "avis/simulation/time.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <ranges>
#include <set>
#include <string>
#include <variant>

namespace avis::simulation
{
    namespace
    {
        std::string index_path(const std::string_view path, const std::size_t i)
        {
            return std::format("{}[{}]", path, i);
        }

        std::string join(const std::string_view parent, const std::string_view child)
        {
            return parent.empty() ? std::string{ child } : std::format("{}.{}", parent, child);
        }

        // A list of names for messages: "a, b, c", or "none"
        template<typename Range>
        std::string name_list(const Range& names)
        {
            std::string text;
            for (const auto& name : names)
            {
                text += text.empty() ? "" : ", ";
                text += name;
            }
            return text.empty() ? std::string{ "none" } : text;
        }

        // Collects the diagnostics of one file, located through that file's key paths
        class checker
        {
        public:
            checker(std::vector<diagnostic>& out, const path_locations& locations, const std::string_view role) :
                out_{ &out },
                locations_{ &locations },
                role_{ role }
            {}

            // The full path of a path within the file
            std::string path(const std::string_view within) const
            {
                return join(role_, within);
            }

            void error(const std::string_view within, std::string message) const
            {
                add(diagnostic_severity::error, within, std::move(message));
            }

            void warning(const std::string_view within, std::string message) const
            {
                add(diagnostic_severity::warning, within, std::move(message));
            }

        private:
            void add(const diagnostic_severity severity, const std::string_view within, std::string message) const
            {
                std::string full = path(within);
                std::optional<source_location> location = locate(*locations_, full);
                out_->push_back(diagnostic{ severity, std::move(full), std::move(message), std::move(location) });
            }

            std::vector<diagnostic>* out_;
            const path_locations* locations_;
            std::string role_;
        };

        std::string role_of(const loaded_host& host)
        {
            return host.id.empty() ? std::string{ "host" } : host.id;
        }

        bool is_offered_scale(const double scale) noexcept
        {
            return std::ranges::any_of(
                finite_time_scales,
                [&](const time_scale& offered)
                {
                    const double value = offered.to_double();
                    return std::abs(scale - value) <= 1e-9 * value;
                });
        }

        std::string offered_scales()
        {
            std::string text;
            for (const time_scale& offered : finite_time_scales)
            {
                text += text.empty() ? "" : ", ";
                text += std::format("{}", offered.to_double());
            }
            return text;
        }

        bool reported(const std::vector<diagnostic>& diagnostics, const std::string_view path)
        {
            return std::ranges::any_of(
                diagnostics,
                [&](const diagnostic& d) { return d.severity == diagnostic_severity::error && d.path == path; });
        }

        // A referenced file that couldn't be read, unless the loader already said so
        void check_read(
            const checker& check,
            const std::vector<diagnostic>& loaded,
            const std::string_view within,
            const std::filesystem::path& file,
            const bool read)
        {
            if (!read && !reported(loaded, check.path(within)))
            {
                check.error(within, std::format("'{}' can't be read", file.generic_string()));
            }
        }

        // --- Scenario ---

        void check_simulation(const checker& check, const simulation_settings& simulation)
        {
            if (!validate_delta_time(simulation.timestep))
            {
                check.error(
                    "simulation.timestep",
                    std::format(
                        "{} is outside {} to {}",
                        format_duration(simulation.timestep),
                        format_duration(minimum_delta_time),
                        format_duration(maximum_delta_time)));
            }
            if (!is_offered_scale(simulation.time_scale))
            {
                check.error(
                    "simulation.time_scale",
                    std::format("{} isn't an offered scale ({})", simulation.time_scale, offered_scales()));
            }
            if (const auto* duration = std::get_if<simulation_duration>(&simulation.duration);
                duration != nullptr && duration->count() <= 0)
            {
                check.error("simulation.duration", "must be greater than 0s, or recorded");
            }
        }

        void check_host_ids(const checker& check, const scenario& s)
        {
            for (std::size_t i = 0; i < s.hosts.size(); ++i)
            {
                const std::string& id = s.hosts[i].id;
                const std::string id_path = index_path("hosts", i) + ".id";
                if (!is_valid_run_id(id))
                {
                    check.error(
                        id_path, std::format("'{}' isn't a valid host id: use only A-Z, a-z, 0-9, _ and -", id));
                }
                for (std::size_t j = 0; j < i; ++j)
                {
                    if (s.hosts[j].id == id)
                    {
                        check.error(id_path, std::format("'{}' is also the id of hosts[{}]", id, j));
                        break;
                    }
                }
            }
            if (s.hosts.size() > supported_host_count)
            {
                check.warning(
                    index_path("hosts", supported_host_count),
                    std::format(
                        "this iteration runs {} host; the run has {}, and the World may refuse the others",
                        supported_host_count,
                        s.hosts.size()));
            }
        }

        // The scenario's names against the world setup's
        void check_host_names(const checker& check, const scenario& s, const world_setup* world)
        {
            std::set<std::string_view> spawns;
            std::set<std::string_view> routes;
            if (world != nullptr)
            {
                for (const spawn_point& spawn : world->spawns)
                {
                    spawns.insert(spawn.name);
                }
                for (const route_definition& route : world->routes)
                {
                    routes.insert(route_name(route));
                }
            }

            for (std::size_t i = 0; i < s.hosts.size(); ++i)
            {
                const host_entry& host = s.hosts[i];
                const std::string host_path = index_path("hosts", i);
                if (world != nullptr && !spawns.contains(host.spawn))
                {
                    check.error(
                        host_path + ".spawn",
                        std::format("'{}' isn't a spawn of the world setup ({})", host.spawn, name_list(spawns)));
                }
                if (world != nullptr && host.route && !routes.contains(*host.route))
                {
                    check.error(
                        host_path + ".route",
                        std::format("'{}' isn't a route of the world setup ({})", *host.route, name_list(routes)));
                }
                // A world setup declares no groups: a group is the hosts that name it, and `shared` always exists
                if (host.visibility_group != shared_visibility_group && !is_valid_run_id(host.visibility_group))
                {
                    check.error(
                        host_path + ".visibility_group",
                        std::format(
                            "'{}' isn't a valid visibility group: use only A-Z, a-z, 0-9, _ and -",
                            host.visibility_group));
                }
            }
        }

        bool names_host(const scenario& s, const std::string_view id)
        {
            return std::ranges::any_of(s.hosts, [&](const host_entry& h) { return h.id == id; });
        }

        std::string host_ids(const scenario& s)
        {
            return name_list(s.hosts | std::views::transform(&host_entry::id));
        }

        void check_visualization(const checker& check, const scenario& s)
        {
            const visualization_settings& v = s.visualization;

            if (!(v.lidar.point_size > 0.0))
            {
                check.error(
                    "visualization.lidar.point_size",
                    std::format("{} must be greater than 0m", format_distance(v.lidar.point_size)));
            }

            if (const auto* sun = std::get_if<sun_override>(&v.environment.sun))
            {
                const double elevation = sun->elevation.radians();
                if (!std::isfinite(elevation) || std::abs(elevation) > std::numbers::pi / 2 + 1e-12)
                {
                    check.error(
                        "visualization.environment.sun.elevation",
                        std::format("{} is outside -90deg to 90deg", format_angle(sun->elevation)));
                }
                if (!std::isfinite(sun->azimuth.radians()))
                {
                    check.error("visualization.environment.sun.azimuth", "must be finite");
                }
                if (!(sun->illuminance >= 0.0) || !std::isfinite(sun->illuminance))
                {
                    check.error(
                        "visualization.environment.sun.illuminance",
                        std::format("{} lux must be 0 or more", sun->illuminance));
                }
            }

            const follow_camera& follow = v.camera.follow;
            if (!follow.target.empty() && !names_host(s, follow.target))
            {
                check.error(
                    "visualization.camera.follow.target",
                    std::format("'{}' isn't a host of the scenario ({})", follow.target, host_ids(s)));
            }
            if (!std::ranges::all_of(follow.offset, [](const double d) { return std::isfinite(d); }))
            {
                check.error("visualization.camera.follow.offset", "must be three finite numbers");
            }
            if (follow.lag.count() < 0)
            {
                check.error("visualization.camera.follow.lag", "must be 0s or more");
            }

            for (const auto& host : v.layers | std::views::keys)
            {
                if (!names_host(s, host))
                {
                    check.error(
                        join("visualization.layers", host),
                        std::format("'{}' isn't a host of the scenario ({})", host, host_ids(s)));
                }
            }

            for (std::size_t i = 0; i < v.plots.size(); ++i)
            {
                const std::vector<std::string>& signals = v.plots[i].signals;
                for (std::size_t j = 0; j < signals.size(); ++j)
                {
                    const std::string signal_path = index_path(index_path("visualization.plots", i) + ".signals", j);
                    const std::string_view signal = signals[j];
                    const std::size_t slash = signal.find('/');
                    if (slash == std::string_view::npos || slash == 0 || slash + 1 == signal.size())
                    {
                        check.error(signal_path, std::format("'{}' isn't a signal: <host>/<signal>", signal));
                    }
                    else if (const std::string_view host = signal.substr(0, slash); !names_host(s, host))
                    {
                        check.error(
                            signal_path, std::format("'{}' isn't a host of the scenario ({})", host, host_ids(s)));
                    }
                }
            }

            if (v.pause_on)
            {
                for (std::size_t i = 0; i < v.pause_on->size(); ++i)
                {
                    const std::string& entry = (*v.pause_on)[i];
                    if (const result<pause_set> parsed = pause_set::from_strings(std::span{ &entry, 1 }); !parsed)
                    {
                        check.error(index_path("visualization.pause_on", i), parsed.error().message);
                    }
                }
            }
        }

        // --- World setup ---

        void check_world(const checker& check, const world_setup& w)
        {
            if (const auto* frames = std::get_if<frame_window>(&w.window))
            {
                if (frames->end <= frames->start)
                {
                    check.error(
                        "window.frames",
                        std::format("ends at frame {}, not after its start {}", frames->end, frames->start));
                }
            }
            else if (const auto* times = std::get_if<time_window>(&w.window))
            {
                if (times->start.count() < 0)
                {
                    check.error("window.start", "must be 0s or more");
                }
                if (times->end <= times->start)
                {
                    check.error(
                        "window",
                        std::format(
                            "ends at {}, not after its start {}",
                            format_duration(times->end),
                            format_duration(times->start)));
                }
            }

            if (const auto* radius = std::get_if<double>(&w.active_radius); radius != nullptr && !(*radius > 0.0))
            {
                check.error(
                    "active_radius", std::format("{} must be greater than 0m, or auto", format_distance(*radius)));
            }

            for (std::size_t i = 0; i < w.actors.added.size(); ++i)
            {
                const added_actor& actor = w.actors.added[i];
                if (!std::ranges::all_of(actor.extent, [](const double e) { return e > 0.0 && std::isfinite(e); }))
                {
                    check.error(
                        index_path("actors.added", i) + ".extent",
                        std::format(
                            "[{}, {}, {}] must be three lengths greater than 0m",
                            actor.extent[0],
                            actor.extent[1],
                            actor.extent[2]));
                }
            }

            // Names resolve by name, so they must be unique; a spawn on a route names a route of the setup
            std::set<std::string_view> routes;
            for (std::size_t i = 0; i < w.routes.size(); ++i)
            {
                const std::string& name = route_name(w.routes[i]);
                if (!routes.insert(name).second)
                {
                    check.error(index_path("routes", i) + ".name", std::format("'{}' names another route too", name));
                }
            }
            std::set<std::string_view> spawns;
            for (std::size_t i = 0; i < w.spawns.size(); ++i)
            {
                const spawn_point& spawn = w.spawns[i];
                const std::string spawn_path = index_path("spawns", i);
                if (!spawns.insert(spawn.name).second)
                {
                    check.error(spawn_path + ".name", std::format("'{}' names another spawn too", spawn.name));
                }
                if (const auto* on_route = std::get_if<route_spawn>(&spawn.placement))
                {
                    if (!routes.contains(on_route->route))
                    {
                        check.error(
                            spawn_path + ".on_route",
                            std::format(
                                "'{}' isn't a route of the world setup ({})", on_route->route, name_list(routes)));
                    }
                    if (!(on_route->at >= 0.0))
                    {
                        check.error(spawn_path + ".at", "must be 0m or more along the route");
                    }
                }
            }
        }

        // --- Host setup ---

        bool finite_mount(const mount_pose& mount) noexcept
        {
            return std::ranges::all_of(mount.position, [](const double d) { return std::isfinite(d); }) &&
                   std::ranges::all_of(mount.rotation, [](const angle& a) { return std::isfinite(a.radians()); });
        }

        void check_host(const checker& check, const host_setup& h, const std::size_t mesh_bytes)
        {
            std::set<std::string_view> names;
            for (std::size_t i = 0; i < h.sensors.size(); ++i)
            {
                const sensor_entry& sensor = h.sensors[i];
                const std::string sensor_path = index_path("sensors", i);
                if (sensor.name.empty())
                {
                    check.error(sensor_path + ".name", "must not be empty");
                }
                else if (!names.insert(sensor.name).second)
                {
                    check.error(
                        sensor_path + ".name", std::format("'{}' names another sensor of this host too", sensor.name));
                }
                if (!finite_mount(sensor.mount))
                {
                    check.error(sensor_path + ".mount", "must be six finite numbers: [x, y, z, roll, pitch, yaw]");
                }
                if (sensor.rate_hz && !(*sensor.rate_hz > 0.0 && std::isfinite(*sensor.rate_hz)))
                {
                    check.error(sensor_path + ".rate_hz", std::format("{} must be greater than 0", *sensor.rate_hz));
                }
                if (sensor.phase.count() < 0)
                {
                    check.error(sensor_path + ".phase_ns", "must be 0 or more");
                }
                const bool foreign_camera = sensor.camera && sensor.kind != sensor_kind::camera;
                const bool foreign_lidar = sensor.lidar && sensor.kind != sensor_kind::lidar;
                if (foreign_camera || foreign_lidar)
                {
                    check.error(
                        sensor_path + ".kind_parameters",
                        std::format(
                            "{} parameters on a {} sensor",
                            foreign_camera ? "camera" : "lidar",
                            to_string(sensor.kind)));
                }
            }

            // The meshes travel in one bulk request (02 §4)
            if (mesh_bytes > vehicle_mesh_limit)
            {
                check.error(
                    "vehicle",
                    std::format(
                        "the contact mesh and display model are {} bytes together, over the {} MiB limit",
                        mesh_bytes,
                        vehicle_mesh_limit >> 20));
            }
            // actuation_delay is a whole number of steps, unsigned: always >= 0
        }
    } // namespace

    bool is_valid_run_id(const std::string_view id) noexcept
    {
        return !id.empty() && std::ranges::all_of(
                                  id,
                                  [](const char c)
                                  {
                                      return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                             (c >= '0' && c <= '9') || c == '_' || c == '-';
                                  });
    }

    std::vector<diagnostic> validate_local(const run_files& run)
    {
        std::vector<diagnostic> out;
        const auto& scenario_value = run.scenario_file.parsed.value;
        if (!scenario_value)
        {
            return out;
        }
        const scenario& s = *scenario_value;
        const checker scenario_check{ out, run.scenario_file.parsed.locations, "" };

        const world_setup* world = nullptr;
        if (run.world_file)
        {
            check_read(scenario_check, run.diagnostics, "world.setup", run.world_file->path, run.world_file->read);
            if (run.world_file->parsed.value)
            {
                world = &*run.world_file->parsed.value;
            }
        }

        check_simulation(scenario_check, s.simulation);
        check_host_ids(scenario_check, s);
        check_host_names(scenario_check, s, world);
        check_visualization(scenario_check, s);

        if (world != nullptr)
        {
            check_world(checker{ out, run.world_file->parsed.locations, "world" }, *world);
        }

        const std::size_t count = std::min(run.hosts.size(), s.hosts.size());
        for (std::size_t i = 0; i < count; ++i)
        {
            const loaded_host& host = run.hosts[i];
            check_read(
                scenario_check, run.diagnostics, index_path("hosts", i) + ".setup", host.setup.path, host.setup.read);
            const auto& setup = host.setup.parsed.value;
            if (!setup)
            {
                continue;
            }
            const checker host_check{ out, host.setup.parsed.locations, role_of(host) };
            check_read(
                host_check,
                run.diagnostics,
                "vehicle.contact_mesh.file",
                host.contact_mesh.path,
                host.contact_mesh.read);
            if (host.display_model)
            {
                check_read(
                    host_check,
                    run.diagnostics,
                    "vehicle.display_model.file",
                    host.display_model->path,
                    host.display_model->read);
            }
            check_host(
                host_check,
                *setup,
                host.contact_mesh.bytes.size() + (host.display_model ? host.display_model->bytes.size() : 0));
        }
        return out;
    }

    std::vector<diagnostic> validate_host_setup(
        const host_setup& setup,
        const std::size_t mesh_bytes,
        const path_locations& locations,
        const std::string_view role)
    {
        std::vector<diagnostic> out;
        check_host(checker{ out, locations, role }, setup, mesh_bytes);
        return out;
    }
} // namespace avis::simulation
