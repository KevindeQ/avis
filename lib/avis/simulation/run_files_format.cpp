// Canonical saving of run files (docs/design/04-scenario-and-dataset.md §2.7, D-07, docs/tasks/15-scenario.md §15.6)

#include "yaml_block.h"

#include "avis/simulation/run_files_yaml.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace avis::simulation
{
    namespace
    {
        bool equals_ignoring_case(const std::string_view a, const std::string_view b) noexcept
        {
            return a.size() == b.size() && std::ranges::equal(
                                               a,
                                               b,
                                               [](const char x, const char y)
                                               {
                                                   return std::tolower(static_cast<unsigned char>(x)) ==
                                                          std::tolower(static_cast<unsigned char>(y));
                                               });
        }

        // Whether a string must be quoted to read back as the same string: one YAML reads as null (which the loader
        // takes as empty) or as a boolean, one with control characters, or one with surrounding spaces
        bool needs_quotes(const std::string_view text) noexcept
        {
            if (text.empty() || text.front() == ' ' || text.back() == ' ')
            {
                return true;
            }
            for (const std::string_view word : { "~", "null", "true", "false", "yes", "no", "on", "off", "y", "n" })
            {
                if (equals_ignoring_case(text, word))
                {
                    return true;
                }
            }
            return std::ranges::any_of(text, [](const char c) { return static_cast<unsigned char>(c) < 0x20; });
        }

        // The shortest text that reads back as the same double
        std::string number(const double value)
        {
            return std::format("{}", value == 0.0 ? 0.0 : value);
        }

        std::string boolean(const bool value)
        {
            return value ? "true" : "false";
        }

        // An angle of a mount: bare radians (04 §2.4), or degrees with their unit. Angle literals have no exponent,
        // so the bare form is format_angle's fixed notation without "rad".
        std::string mount_angle(const angle value)
        {
            std::string text = format_angle(value);
            if (value.unit == angle_unit::radians)
            {
                text.resize(text.size() - std::string_view{ "rad" }.size());
            }
            return text;
        }

        // Streams one file through yaml-cpp's emitter. Each map has the path the loader gives it ("hosts[0]",
        // "visualization.lidar"); when a map ends, the unknown keys under it that no inner map took are written at its
        // end, in the order they were read.
        class writer
        {
        public:
            explicit writer(const std::vector<unknown_key>& unknown_keys) :
                unknown_keys_{ &unknown_keys },
                written_(unknown_keys.size(), false)
            {
                out_.SetIndent(2);
            }

            // Whether an unknown key not yet written lies under path, so its map must be written even when it would be
            // left out
            bool needs(const std::string_view path) const
            {
                const std::string prefix = std::format("{}.", path);
                for (std::size_t i = 0; i < unknown_keys_->size(); ++i)
                {
                    if (!written_[i] && (*unknown_keys_)[i].path.starts_with(prefix))
                    {
                        return true;
                    }
                }
                return false;
            }

            void begin_map(std::string path)
            {
                out_ << YAML::BeginMap;
                paths_.push_back(std::move(path));
            }

            void end_map()
            {
                write_unknown_keys(paths_.back());
                paths_.pop_back();
                out_ << YAML::EndMap;
            }

            void begin_list()
            {
                out_ << YAML::BeginSeq;
            }

            void begin_list_flow()
            {
                out_ << YAML::Flow << YAML::BeginSeq;
            }

            void end_list()
            {
                out_ << YAML::EndSeq;
            }

            void key(const std::string_view name)
            {
                out_ << YAML::Key;
                text(name);
                out_ << YAML::Value;
            }

            // A string, quoted when it must be
            void text(const std::string_view value)
            {
                if (needs_quotes(value))
                {
                    out_ << YAML::DoubleQuoted;
                }
                out_ << std::string{ value };
            }

            // A literal (a duration, a hash, a number) as it is
            void literal(const std::string& value)
            {
                out_ << value;
            }

            void flow_literals(const std::span<const std::string> values)
            {
                out_ << YAML::Flow << YAML::BeginSeq;
                for (const std::string& value : values)
                {
                    literal(value);
                }
                out_ << YAML::EndSeq;
            }

            void flow_texts(const std::span<const std::string> values)
            {
                out_ << YAML::Flow << YAML::BeginSeq;
                for (const std::string& value : values)
                {
                    text(value);
                }
                out_ << YAML::EndSeq;
            }

            void flow_numbers(const std::span<const double> values)
            {
                out_ << YAML::Flow << YAML::BeginSeq;
                for (const double value : values)
                {
                    literal(number(value));
                }
                out_ << YAML::EndSeq;
            }

            // A free-form block, kept as YAML text, in block style
            void block(const std::string& yaml)
            {
                YAML::Node node = YAML::Load(yaml);
                detail::to_block_style(node);
                out_ << node;
            }

            // The map called name at path, when it has content or an unknown key lies under it
            template<typename Body>
            void section(const std::string_view name, std::string path, const bool has_content, Body body)
            {
                if (!has_content && !needs(path))
                {
                    return;
                }
                key(name);
                begin_map(std::move(path));
                body();
                end_map();
            }

            std::string finish()
            {
                std::string text = out_.c_str();
                text += '\n';
                return text;
            }

        private:
            void write_unknown_keys(const std::string& path)
            {
                const std::string prefix = path.empty() ? std::string{} : std::format("{}.", path);
                for (std::size_t i = 0; i < unknown_keys_->size(); ++i)
                {
                    const unknown_key& unknown = (*unknown_keys_)[i];
                    if (written_[i] || !unknown.path.starts_with(prefix) || unknown.path.size() == prefix.size())
                    {
                        continue;
                    }
                    written_[i] = true;
                    key(std::string_view{ unknown.path }.substr(prefix.size()));
                    out_ << YAML::Load(unknown.yaml);
                }
            }

            YAML::Emitter out_;
            const std::vector<unknown_key>* unknown_keys_;
            std::vector<bool> written_;
            std::vector<std::string> paths_;
        };

        std::string index_path(const std::string_view path, const std::size_t i)
        {
            return std::format("{}[{}]", path, i);
        }

        void write_type_key(writer& w, const run_file_kind kind)
        {
            w.key(type_key(kind));
            w.literal(std::to_string(schema_version(kind)));
        }

        void write_reference(writer& w, const std::string_view name, const std::string& path, const file_reference& ref)
        {
            w.key(name);
            w.begin_map(path);
            w.key("file");
            w.text(ref.path);
            if (ref.hash)
            {
                w.key("hash");
                w.literal(format_hash(*ref.hash));
            }
            w.end_map();
        }

        void write_pose(writer& w, const std::string& path, const setup_pose& pose)
        {
            w.key("pose");
            w.begin_map(path);
            w.key("position");
            std::vector<double> position{ pose.x, pose.y };
            if (pose.z)
            {
                position.push_back(*pose.z);
            }
            w.flow_numbers(position);
            if (pose.yaw != angle{})
            {
                w.key("yaw");
                w.literal(format_angle(pose.yaw));
            }
            w.end_map();
        }

        // --- Scenario ---

        void write_visualization(writer& w, const visualization_settings& v)
        {
            const visualization_settings defaults;

            w.section(
                "lidar",
                "visualization.lidar",
                v.lidar != defaults.lidar,
                [&]
                {
                    if (v.lidar.color_mode != defaults.lidar.color_mode)
                    {
                        w.key("color_mode");
                        w.literal(std::string{ to_string(v.lidar.color_mode) });
                    }
                    if (v.lidar.point_size != defaults.lidar.point_size)
                    {
                        w.key("point_size");
                        w.literal(number(v.lidar.point_size));
                    }
                });

            w.section(
                "environment",
                "visualization.environment",
                v.environment != defaults.environment,
                [&]
                {
                    if (const auto* sun = std::get_if<sun_override>(&v.environment.sun))
                    {
                        w.key("sun");
                        w.begin_map("visualization.environment.sun");
                        w.key("azimuth");
                        w.literal(format_angle(sun->azimuth));
                        w.key("elevation");
                        w.literal(format_angle(sun->elevation));
                        w.key("illuminance");
                        w.literal(number(sun->illuminance));
                        w.end_map();
                    }
                    if (v.environment.sky != defaults.environment.sky)
                    {
                        w.key("sky");
                        w.text(v.environment.sky);
                    }
                });

            w.section(
                "camera",
                "visualization.camera",
                v.camera != defaults.camera,
                [&]
                {
                    if (v.camera.mode != defaults.camera.mode)
                    {
                        w.key("mode");
                        w.literal(std::string{ to_string(v.camera.mode) });
                    }
                    const follow_camera& follow = v.camera.follow;
                    const follow_camera& follow_defaults = defaults.camera.follow;
                    w.section(
                        "follow",
                        "visualization.camera.follow",
                        follow != follow_defaults,
                        [&]
                        {
                            if (follow.target != follow_defaults.target)
                            {
                                w.key("target");
                                w.text(follow.target);
                            }
                            if (follow.offset != follow_defaults.offset)
                            {
                                w.key("offset");
                                w.flow_numbers(follow.offset);
                            }
                            if (follow.lag != follow_defaults.lag)
                            {
                                w.key("lag");
                                w.literal(format_duration(follow.lag));
                            }
                        });
                });

            if (!v.layers.empty())
            {
                w.key("layers");
                w.begin_map("visualization.layers");
                for (const auto& [host, layers] : v.layers)
                {
                    w.key(host);
                    w.flow_texts(layers);
                }
                w.end_map();
            }

            if (!v.plots.empty())
            {
                w.key("plots");
                w.begin_list();
                for (std::size_t i = 0; i < v.plots.size(); ++i)
                {
                    w.begin_map(index_path("visualization.plots", i));
                    w.key("signals");
                    w.flow_texts(v.plots[i].signals);
                    w.end_map();
                }
                w.end_list();
            }

            if (v.pause_on)
            {
                w.key("pause_on");
                w.flow_texts(*v.pause_on);
            }
        }

        // --- Host setup ---

        void write_kind_parameters(writer& w, const std::string& path, const sensor_entry& sensor)
        {
            if (sensor.kind == sensor_kind::camera && sensor.camera)
            {
                const camera_kind_settings& camera = *sensor.camera;
                w.key("kind_parameters");
                w.begin_map(path);
                if (camera.width)
                {
                    w.key("width");
                    w.literal(std::to_string(*camera.width));
                }
                if (camera.height)
                {
                    w.key("height");
                    w.literal(std::to_string(*camera.height));
                }
                if (camera.format)
                {
                    w.key("format");
                    w.text(*camera.format);
                }
                if (camera.encoding)
                {
                    w.key("encoding");
                    w.text(*camera.encoding);
                }
                if (camera.calibration && !camera.calibration->empty())
                {
                    w.key("calibration");
                    w.block(*camera.calibration);
                }
                if (camera.max_distance)
                {
                    w.key("max_distance");
                    w.literal(format_distance(*camera.max_distance));
                }
                if (camera.see_own_vehicle)
                {
                    w.key("see_own_vehicle");
                    w.literal(boolean(*camera.see_own_vehicle));
                }
                w.end_map();
            }
            else if (sensor.kind == sensor_kind::lidar && sensor.lidar)
            {
                const lidar_kind_settings& lidar = *sensor.lidar;
                w.key("kind_parameters");
                w.begin_map(path);
                if (lidar.encoding)
                {
                    w.key("encoding");
                    w.text(*lidar.encoding);
                }
                if (lidar.channels)
                {
                    w.key("channels");
                    w.flow_texts(*lidar.channels);
                }
                if (lidar.see_own_vehicle)
                {
                    w.key("see_own_vehicle");
                    w.literal(boolean(*lidar.see_own_vehicle));
                }
                w.end_map();
            }
        }

        void write_sensor(writer& w, const std::string& path, const sensor_entry& sensor)
        {
            w.begin_map(path);
            w.key("name");
            w.text(sensor.name);
            w.key("kind");
            w.literal(std::string{ to_string(sensor.kind) });
            w.key("model");
            w.text(sensor.model);
            if (sensor.binding != pose_binding::vehicle)
            {
                w.key("pose_binding");
                w.literal(std::string{ to_string(sensor.binding) });
            }
            if (sensor.mount != mount_pose{})
            {
                w.key("mount");
                std::vector<std::string> values;
                for (const double p : sensor.mount.position)
                {
                    values.push_back(number(p));
                }
                for (const angle& a : sensor.mount.rotation)
                {
                    values.push_back(mount_angle(a));
                }
                w.flow_literals(values);
            }
            if (sensor.rate_hz)
            {
                w.key("rate_hz");
                w.literal(number(*sensor.rate_hz));
            }
            if (sensor.phase.count() != 0)
            {
                w.key("phase_ns");
                w.literal(std::to_string(sensor.phase.count()));
            }
            write_kind_parameters(w, path + ".kind_parameters", sensor);
            if (!sensor.parameters.empty())
            {
                w.key("parameters");
                w.block(sensor.parameters);
            }
            w.end_map();
        }
    } // namespace

    std::string format_scenario(const scenario& s)
    {
        writer w{ s.unknown_keys };
        w.begin_map("");
        write_type_key(w, run_file_kind::scenario);
        if (!s.name.empty())
        {
            w.key("name");
            w.text(s.name);
        }
        if (!s.description.empty())
        {
            w.key("description");
            w.text(s.description);
        }

        w.key("simulation");
        w.begin_map("simulation");
        w.key("timestep");
        w.literal(format_duration(s.simulation.timestep));
        w.key("random_seed");
        w.literal(std::to_string(s.simulation.random_seed));
        w.key("duration");
        if (const auto* duration = std::get_if<simulation_duration>(&s.simulation.duration))
        {
            w.literal(format_duration(*duration));
        }
        else
        {
            w.literal("recorded");
        }
        w.key("time_scale");
        w.literal(number(s.simulation.time_scale));
        w.end_map();

        w.key("world");
        w.begin_map("world");
        w.key("setup");
        w.text(s.world.path);
        if (s.world.hash)
        {
            w.key("hash");
            w.literal(format_hash(*s.world.hash));
        }
        w.end_map();

        w.key("hosts");
        w.begin_list();
        for (std::size_t i = 0; i < s.hosts.size(); ++i)
        {
            const host_entry& host = s.hosts[i];
            w.begin_map(index_path("hosts", i));
            w.key("id");
            w.text(host.id);
            w.key("setup");
            w.text(host.setup.path);
            if (host.setup.hash)
            {
                w.key("hash");
                w.literal(format_hash(*host.setup.hash));
            }
            w.key("spawn");
            w.text(host.spawn);
            if (host.route)
            {
                w.key("route");
                w.text(*host.route);
            }
            if (host.visibility_group != host_entry{}.visibility_group)
            {
                w.key("visibility_group");
                w.text(host.visibility_group);
            }
            w.end_map();
        }
        w.end_list();

        w.section(
            "visualization",
            "visualization",
            s.visualization != visualization_settings{},
            [&] { write_visualization(w, s.visualization); });
        w.end_map();
        return w.finish();
    }

    std::string format_world_setup(const world_setup& ws)
    {
        writer w{ ws.unknown_keys };
        w.begin_map("");
        write_type_key(w, run_file_kind::world_setup);
        if (!ws.name.empty())
        {
            w.key("name");
            w.text(ws.name);
        }

        w.key("world");
        w.begin_map("world");
        w.key("id");
        w.text(ws.world.id);
        if (ws.world.manifest_hash)
        {
            w.key("manifest_hash");
            w.literal(format_hash(*ws.world.manifest_hash));
        }
        w.end_map();

        w.key("window");
        w.begin_map("window");
        if (const auto* frames = std::get_if<frame_window>(&ws.window))
        {
            w.key("frames");
            w.begin_map("window.frames");
            w.key("start");
            w.literal(std::to_string(frames->start));
            w.key("end");
            w.literal(std::to_string(frames->end));
            w.end_map();
        }
        else if (const auto* times = std::get_if<time_window>(&ws.window))
        {
            w.key("start");
            w.literal(format_duration(times->start));
            w.key("end");
            w.literal(format_duration(times->end));
        }
        w.end_map();

        const actor_settings actor_defaults;
        w.section(
            "actors",
            "actors",
            ws.actors != actor_defaults,
            [&]
            {
                if (ws.actors.recorded != actor_defaults.recorded)
                {
                    w.key("recorded");
                    w.literal(boolean(ws.actors.recorded));
                }
                if (ws.actors.stationary != actor_defaults.stationary)
                {
                    w.key("stationary");
                    w.literal(std::string{ to_string(ws.actors.stationary) });
                }
                if (!ws.actors.added.empty())
                {
                    w.key("added");
                    w.begin_list();
                    for (std::size_t i = 0; i < ws.actors.added.size(); ++i)
                    {
                        const added_actor& actor = ws.actors.added[i];
                        const std::string actor_path = index_path("actors.added", i);
                        w.begin_map(actor_path);
                        w.key("class");
                        w.text(actor.class_name);
                        write_pose(w, actor_path + ".pose", actor.pose);
                        w.key("extent");
                        w.flow_numbers(actor.extent);
                        w.end_map();
                    }
                    w.end_list();
                }
            });

        if (!ws.routes.empty())
        {
            w.key("routes");
            w.begin_list();
            for (std::size_t i = 0; i < ws.routes.size(); ++i)
            {
                w.begin_map(index_path("routes", i));
                w.key("name");
                w.text(route_name(ws.routes[i]));
                if (const auto* drawn = std::get_if<drawn_route>(&ws.routes[i]))
                {
                    w.key("points");
                    w.begin_list_flow();
                    for (const auto& point : drawn->points)
                    {
                        w.flow_numbers(point);
                    }
                    w.end_list();
                    if (!drawn->speed_hints.empty())
                    {
                        w.key("speed_hints");
                        w.flow_numbers(drawn->speed_hints);
                    }
                }
                w.end_map();
            }
            w.end_list();
        }

        if (!ws.spawns.empty())
        {
            w.key("spawns");
            w.begin_list();
            for (std::size_t i = 0; i < ws.spawns.size(); ++i)
            {
                const spawn_point& spawn = ws.spawns[i];
                const std::string spawn_path = index_path("spawns", i);
                w.begin_map(spawn_path);
                w.key("name");
                w.text(spawn.name);
                if (const auto* on_route = std::get_if<route_spawn>(&spawn.placement))
                {
                    w.key("on_route");
                    w.text(on_route->route);
                    w.key("at");
                    w.literal(format_distance(on_route->at));
                }
                else
                {
                    write_pose(w, spawn_path + ".pose", std::get<pose_spawn>(spawn.placement).pose);
                }
                w.end_map();
            }
            w.end_list();
        }

        if (const auto* cell = std::get_if<cell_xyz>(&ws.run_anchor))
        {
            w.key("run_anchor");
            w.literal(format_cell_id(*cell));
        }
        if (const auto* radius = std::get_if<double>(&ws.active_radius))
        {
            w.key("active_radius");
            w.literal(format_distance(*radius));
        }
        w.end_map();
        return w.finish();
    }

    std::string format_host_setup(const host_setup& h)
    {
        writer w{ h.unknown_keys };
        w.begin_map("");
        write_type_key(w, run_file_kind::host_setup);
        if (!h.name.empty())
        {
            w.key("name");
            w.text(h.name);
        }

        w.key("vehicle");
        w.begin_map("vehicle");
        write_reference(w, "contact_mesh", "vehicle.contact_mesh", h.vehicle.contact_mesh);
        if (h.vehicle.display_model)
        {
            write_reference(w, "display_model", "vehicle.display_model", *h.vehicle.display_model);
        }
        w.end_map();

        if (!h.sensors.empty())
        {
            w.key("sensors");
            w.begin_list();
            for (std::size_t i = 0; i < h.sensors.size(); ++i)
            {
                write_sensor(w, index_path("sensors", i), h.sensors[i]);
            }
            w.end_list();
        }

        w.key("model");
        w.begin_map("model");
        w.key("name");
        w.text(h.model.name);
        if (!h.model.parameters.empty())
        {
            w.key("parameters");
            w.block(h.model.parameters);
        }
        w.end_map();

        const privileged_settings privileged_defaults;
        w.section(
            "privileged",
            "privileged",
            h.privileged != privileged_defaults,
            [&]
            {
                if (h.privileged.ideal_objects != privileged_defaults.ideal_objects)
                {
                    w.key("ideal_objects");
                    w.literal(boolean(h.privileged.ideal_objects));
                }
                if (h.privileged.world_geometry != privileged_defaults.world_geometry)
                {
                    w.key("world_geometry");
                    w.literal(boolean(h.privileged.world_geometry));
                }
            });

        if (h.actuation_delay != 0)
        {
            w.key("actuation_delay");
            w.literal(std::to_string(h.actuation_delay));
        }
        w.end_map();
        return w.finish();
    }
} // namespace avis::simulation
