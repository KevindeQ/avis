// Catalogue views and the catalogue checks of a run (docs/design/04-scenario-and-dataset.md §2.5,
// docs/tasks/15-scenario.md §15.8)

#include "avis/simulation/catalogue.h"

#include "avis/simulation/literals.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>
#include <string>
#include <utility>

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

        template<typename Range>
        std::string name_list(Range&& names)
        {
            std::string text;
            for (const auto& name : names)
            {
                text += text.empty() ? "" : ", ";
                text += name;
            }
            return text.empty() ? std::string{ "none" } : text;
        }

        std::string hash_text(const std::uint64_t hash)
        {
            return std::format("{:016x}", hash);
        }

        // Collects the diagnostics of one file, located through that file's key paths (as validate_local's)
        class checker
        {
        public:
            checker(std::vector<diagnostic>& out, const path_locations& locations, const std::string_view role) :
                out_{ &out },
                locations_{ &locations },
                role_{ role }
            {}

            std::string path(const std::string_view within) const
            {
                return join(role_, within);
            }

            void error(const std::string_view within, std::string message) const
            {
                add(diagnostic_severity::error, path(within), std::move(message));
            }

            void warning(const std::string_view within, std::string message) const
            {
                add(diagnostic_severity::warning, path(within), std::move(message));
            }

            // A parameter block against a schema; the diagnostics' paths are already full
            void
                parameters(const parameter_schema& schema, const std::string& yaml, const std::string_view within) const
            {
                parameter_validation validation = validate_parameters(schema, yaml, path(within));
                for (diagnostic& d : validation.diagnostics)
                {
                    if (!d.location)
                    {
                        d.location = locate(*locations_, d.path);
                    }
                    out_->push_back(std::move(d));
                }
            }

        private:
            void add(const diagnostic_severity severity, std::string full, std::string message) const
            {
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

        bool contains(const std::vector<std::string>& names, const std::string_view name)
        {
            return std::ranges::find(names, name) != names.end();
        }

        // --- World ---

        void check_window(const checker& check, const world_setup& w, const catalogue_world& world)
        {
            if (const auto* frames = std::get_if<frame_window>(&w.window))
            {
                if (world.frame_count && frames->end >= *world.frame_count)
                {
                    check.error(
                        "window.frames.end",
                        *world.frame_count == 0 ?
                            std::format(
                                "frame {} is past the main drive's timeline, which has no frames", frames->end) :
                            std::format(
                                "frame {} is past the main drive's last frame {}",
                                frames->end,
                                *world.frame_count - 1));
                }
            }
            else if (const auto* times = std::get_if<time_window>(&w.window))
            {
                if (times->end > world.recorded_time.length())
                {
                    check.error(
                        "window.end",
                        std::format(
                            "{} is past the end of the recorded time ({})",
                            format_duration(times->end),
                            format_duration(world.recorded_time.length())));
                }
            }
        }

        // The world of the setup in the catalogue, or nullptr (reported)
        const catalogue_world* check_world(const checker& check, const world_setup& w, const world_catalogue& catalogue)
        {
            const catalogue_world* world = catalogue.find_world(w.world.id);
            if (world == nullptr)
            {
                check.error(
                    "world.id",
                    std::format(
                        "'{}' isn't a world of the World ({})",
                        w.world.id,
                        name_list(catalogue.worlds | std::views::transform(&catalogue_world::id))));
                return nullptr;
            }

            if (!w.world.manifest_hash)
            {
                check.warning(
                    "world.manifest_hash",
                    world->manifest_hash ?
                        std::format("isn't pinned; the World's pack is {}", hash_text(*world->manifest_hash)) :
                        std::string{ "isn't pinned" });
            }
            else if (!world->manifest_hash)
            {
                check.error("world.manifest_hash", "the World reports no manifest hash for this world");
            }
            else if (*w.world.manifest_hash != *world->manifest_hash)
            {
                check.error(
                    "world.manifest_hash",
                    std::format(
                        "{} isn't the World's pack {}: the pack changed, or this is another one",
                        hash_text(*w.world.manifest_hash),
                        hash_text(*world->manifest_hash)));
            }

            check_window(check, w, *world);

            for (std::size_t i = 0; i < w.routes.size(); ++i)
            {
                if (const auto* route = std::get_if<pack_route>(&w.routes[i]);
                    route != nullptr && !contains(world->routes, route->name))
                {
                    check.error(
                        index_path("routes", i) + ".name",
                        std::format("'{}' isn't a route of the world ({})", route->name, name_list(world->routes)));
                }
            }
            return world;
        }

        // --- Sensors ---

        void check_sensor(
            const checker& check,
            const sensor_entry& sensor,
            const std::string& sensor_path,
            const world_catalogue& catalogue,
            const catalogue_world* world)
        {
            const catalogue_sensor_model* model = catalogue.find_sensor_model(sensor.model);
            if (model == nullptr)
            {
                check.error(
                    sensor_path + ".model",
                    std::format(
                        "'{}' isn't a sensor model of the World ({})",
                        sensor.model,
                        name_list(
                            catalogue.sensor_models |
                            std::views::filter([&](const catalogue_sensor_model& m) { return m.kind == sensor.kind; }) |
                            std::views::transform(&catalogue_sensor_model::name))));
                return;
            }

            if (model->kind != sensor.kind)
            {
                check.error(
                    sensor_path + ".model",
                    std::format(
                        "'{}' is a {} model, not a {} one",
                        model->name,
                        to_string(model->kind),
                        to_string(sensor.kind)));
            }
            if (std::ranges::find(model->pose_bindings, sensor.binding) == model->pose_bindings.end())
            {
                check.error(
                    sensor_path + ".pose_binding",
                    std::format(
                        "'{}' doesn't serve the {} binding ({})",
                        model->name,
                        to_string(sensor.binding),
                        name_list(
                            model->pose_bindings |
                            std::views::transform([](const pose_binding b) { return to_string(b); }))));
            }

            if (world != nullptr)
            {
                for (const world_content content : model->world_content)
                {
                    if (!world->provides(content))
                    {
                        check.error(
                            sensor_path + ".model",
                            std::format(
                                "'{}' needs {} and the world '{}' has none",
                                model->name,
                                to_string(content),
                                world->id));
                    }
                }
                if (sensor.lidar && sensor.lidar->channels && contains(*sensor.lidar->channels, "intensity") &&
                    !world->has(world_capability::reflectivity))
                {
                    check.warning(
                        sensor_path + ".kind_parameters.channels",
                        std::format(
                            "the world '{}' has no reflectivity: the intensity channel won't be delivered", world->id));
                }
            }

            if (!model->schema_error.empty())
            {
                check.warning(
                    sensor_path + ".parameters",
                    std::format(
                        "aren't checked: the schema of '{}' doesn't parse ({})", model->name, model->schema_error));
            }
            else
            {
                check.parameters(model->schema, sensor.parameters, sensor_path + ".parameters");
            }
        }

        // --- Driving model ---

        void check_model(const checker& check, const model_settings& model, const host_catalogue& host)
        {
            const catalogue_model* entry = host.find_model(model.name);
            if (entry == nullptr)
            {
                check.error(
                    "model.name",
                    std::format(
                        "'{}' isn't a model of the host '{}' ({})",
                        model.name,
                        host.host_id,
                        name_list(host.models | std::views::transform(&catalogue_model::name))));
                return;
            }
            if (!entry->schema_error.empty())
            {
                check.warning(
                    "model.parameters",
                    std::format(
                        "aren't checked: the schema of '{}' doesn't parse ({})", entry->name, entry->schema_error));
                return;
            }
            check.parameters(entry->schema, model.parameters, "model.parameters");
        }
    } // namespace

    std::string_view to_string(const world_capability value) noexcept
    {
        switch (value)
        {
        case world_capability::recorded_actors:
            return "recorded_actors";
        case world_capability::stationary_actors:
            return "stationary_actors";
        case world_capability::semantics:
            return "semantics";
        case world_capability::textures:
            return "textures";
        case world_capability::reflectivity:
            return "reflectivity";
        }
        return "unknown";
    }

    std::string_view to_string(const world_content value) noexcept
    {
        switch (value)
        {
        case world_content::mesh:
            return "mesh";
        case world_content::textures:
            return "textures";
        case world_content::semantics:
            return "semantics";
        case world_content::reflectivity:
            return "reflectivity";
        case world_content::actors:
            return "actors";
        }
        return "unknown";
    }

    bool catalogue_world::has(const world_capability capability) const noexcept
    {
        return std::ranges::find(capabilities, capability) != capabilities.end();
    }

    bool catalogue_world::provides(const world_content content) const noexcept
    {
        switch (content)
        {
        case world_content::mesh:
            return true;
        case world_content::textures:
            return has(world_capability::textures);
        case world_content::semantics:
            return has(world_capability::semantics);
        case world_content::reflectivity:
            return has(world_capability::reflectivity);
        case world_content::actors:
            return has(world_capability::recorded_actors) || has(world_capability::stationary_actors);
        }
        return false;
    }

    const catalogue_world* world_catalogue::find_world(const std::string_view id) const noexcept
    {
        const auto it = std::ranges::find(worlds, id, &catalogue_world::id);
        return it == worlds.end() ? nullptr : &*it;
    }

    const catalogue_sensor_model* world_catalogue::find_sensor_model(const std::string_view name) const noexcept
    {
        const auto it = std::ranges::find(sensor_models, name, &catalogue_sensor_model::name);
        return it == sensor_models.end() ? nullptr : &*it;
    }

    const catalogue_model* host_catalogue::find_model(const std::string_view name) const noexcept
    {
        const auto it = std::ranges::find(models, name, &catalogue_model::name);
        return it == models.end() ? nullptr : &*it;
    }

    std::vector<diagnostic> validate_against_catalogues(
        const run_files& run, const world_catalogue& world, const std::span<const host_catalogue> hosts)
    {
        std::vector<diagnostic> out;
        const auto& scenario_value = run.scenario_file.parsed.value;
        if (!scenario_value)
        {
            return out;
        }

        const catalogue_world* served = nullptr;
        if (run.world_file && run.world_file->parsed.value)
        {
            served = check_world(
                checker{ out, run.world_file->parsed.locations, "world" }, *run.world_file->parsed.value, world);
        }

        const std::size_t count = std::min(run.hosts.size(), scenario_value->hosts.size());
        for (std::size_t i = 0; i < count; ++i)
        {
            const loaded_host& host = run.hosts[i];
            const auto& setup = host.setup.parsed.value;
            if (!setup)
            {
                continue;
            }
            const checker check{ out, host.setup.parsed.locations, role_of(host) };
            for (std::size_t s = 0; s < setup->sensors.size(); ++s)
            {
                check_sensor(check, setup->sensors[s], index_path("sensors", s), world, served);
            }
            if (i < hosts.size())
            {
                check_model(check, setup->model, hosts[i]);
            }
        }
        return out;
    }

    simulation_duration approximate_time_of_frame(
        const recorded_time_range& recorded, const std::uint64_t frame_count, const std::uint64_t frame) noexcept
    {
        if (frame_count < 2)
        {
            return simulation_duration{ 0 };
        }
        const double interval = static_cast<double>(recorded.length().count()) / static_cast<double>(frame_count - 1);
        return simulation_duration{ std::llround(static_cast<double>(frame) * interval) };
    }

    std::uint64_t nearest_frame_for_time(
        const recorded_time_range& recorded, const std::uint64_t frame_count, const simulation_duration time) noexcept
    {
        if (frame_count < 2 || recorded.length().count() <= 0)
        {
            return 0;
        }
        const double interval = static_cast<double>(recorded.length().count()) / static_cast<double>(frame_count - 1);
        const double frame = std::round(static_cast<double>(time.count()) / interval);
        if (!(frame > 0.0))
        {
            return 0;
        }
        const auto last = static_cast<double>(frame_count - 1);
        return frame >= last ? frame_count - 1 : static_cast<std::uint64_t>(frame);
    }
} // namespace avis::simulation
