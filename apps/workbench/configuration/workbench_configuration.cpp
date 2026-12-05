#include "configuration/workbench_configuration.h"

#include "configuration/render_settings_yaml.h"
#include "configuration/representation_settings_yaml.h"
#include "rendering/screenshot_capture.h"
#include "yaml_reading/yaml_reading.h"

#include "avis/io/error.h"
#include "avis/simulation/pause_on_marker.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cwctype>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <system_error>
#include <utility>

namespace avis::workbench::configuration
{
    namespace
    {
        using yaml_reading::is_given;
        using yaml_reading::scalar;
        using yaml_reading::section;

        constexpr std::string_view default_log_file_name = "workbench.log";

        // The sections this file reads; any other top-level key is kept as written
        constexpr std::array<std::string_view, 11> known_sections{
            "runtime",    "logging",  "render",          "representation", "screenshots", "inspection",
            "tile_cache", "lockstep", "local_processes", "zenoh",          "ui",
        };

        constexpr std::array<std::pair<std::string_view, log_level>, 7> level_names{ {
            { "trace", log_level::trace },
            { "debug", log_level::debug },
            { "info", log_level::info },
            { "warn", log_level::warn },
            { "error", log_level::error },
            { "critical", log_level::critical },
            { "off", log_level::off },
        } };

        std::string_view level_name(const log_level level)
        {
            for (const auto& [name, value] : level_names)
            {
                if (value == level)
                {
                    return name;
                }
            }
            return "info";
        }

        // "<source>:" in front of an error that has only "<line>:<column>:", so every error names the file
        error with_source(error failure, const std::string_view source_name)
        {
            if (!source_name.empty())
            {
                failure.message = std::format("{}:{}", source_name, failure.message);
            }
            return failure;
        }

        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.u8string();
            return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
        }

        std::filesystem::path from_utf8(const std::string_view text)
        {
            return std::filesystem::path{ std::u8string_view{ reinterpret_cast<const char8_t*>(text.data()),
                                                              text.size() } };
        }

        error io_failure(const std::error_code& code, const std::string_view what, const std::filesystem::path& path)
        {
            io::error_kind kind = io::error_kind::system_error;
            if (code == std::errc::no_such_file_or_directory)
            {
                kind = io::error_kind::not_found;
            }
            else if (code == std::errc::permission_denied)
            {
                kind = io::error_kind::permission_denied;
            }
            else if (code == std::errc::no_space_on_device)
            {
                kind = io::error_kind::disk_full;
            }
            return io::make_error(kind, std::format("{} {}: {}", what, utf8(path), code.message()));
        }

        bool equal(const runtime_configuration& left, const runtime_configuration& right)
        {
            return left.logging.default_level == right.logging.default_level &&
                   left.logging.levels == right.logging.levels && left.logging.file == right.logging.file &&
                   left.logging.console == right.logging.console &&
                   left.logging.debugger_output == right.logging.debugger_output &&
                   left.thread_pool.capacity == right.thread_pool.capacity &&
                   left.thread_pool.join_warning == right.thread_pool.join_warning &&
                   left.io.threads == right.io.threads && left.io.shutdown_timeout == right.io.shutdown_timeout &&
                   left.parallel.workers == right.parallel.workers &&
                   left.application_threads == right.application_threads;
        }

        // A section kept as written: a mapping, or not given
        result<raw_section>
            read_raw_section(const yaml_reading::reader& reader, const YAML::Node& root, const std::string_view name)
        {
            const YAML::Node node = root[std::string{ name }];
            if (!is_given(node))
            {
                return raw_section{};
            }
            if (auto checked = reader.expect_map(node, name); !checked)
            {
                return std::unexpected{ std::move(checked).error() };
            }
            return raw_section{ YAML::Clone(node) };
        }

        result<screenshot_settings> read_screenshots(const yaml_reading::reader& reader, const YAML::Node& root)
        {
            screenshot_settings settings;
            section screenshots{ reader, root["screenshots"], "screenshots" };
            screenshots.read("folder", settings.folder);
            screenshots.read("include_debug_view", settings.include_debug_view);
            section custom = screenshots.child("custom");
            custom.read("width", settings.custom.width);
            custom.check(
                "width",
                settings.custom.width >= 1 && settings.custom.width <= rendering::maximum_screenshot_width,
                std::format("expected 1 to {}, got {}", rendering::maximum_screenshot_width, settings.custom.width));
            custom.read("height", settings.custom.height);
            custom.check(
                "height",
                settings.custom.height >= 1 && settings.custom.height <= rendering::maximum_screenshot_height,
                std::format("expected 1 to {}, got {}", rendering::maximum_screenshot_height, settings.custom.height));
            if (auto failure = custom.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
            return settings;
        }

        result<inspection_settings> read_inspection(const yaml_reading::reader& reader, const YAML::Node& root)
        {
            inspection_settings settings;
            section inspection{ reader, root["inspection"], "inspection" };
            const YAML::Node pause_on = inspection.given("pause_on");
            if (!inspection.failed() && is_given(pause_on))
            {
                const std::string path = inspection.path_of("pause_on");
                auto entries = reader.text_sequence(pause_on, path);
                if (!entries)
                {
                    return std::unexpected{ std::move(entries).error() };
                }
                if (auto checked = avis::simulation::pause_set::from_strings(*entries); !checked)
                {
                    return std::unexpected{ reader.error_at(pause_on, path, checked.error().message) };
                }
                settings.pause_on = std::move(*entries);
            }
            inspection.read("signal_history_limit", settings.signal_history_limit);
            inspection.check(
                "signal_history_limit",
                settings.signal_history_limit >= 4,
                std::format("expected at least 4, got {}", settings.signal_history_limit));
            if (auto failure = inspection.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
            return settings;
        }

        result<tile_cache_configuration> read_tile_cache(const yaml_reading::reader& reader, const YAML::Node& root)
        {
            tile_cache_configuration settings;
            section tile_cache{ reader, root["tile_cache"], "tile_cache" };
            tile_cache.read("path", settings.path);
            tile_cache.read("size_limit_gib", settings.size_limit_gib);
            tile_cache.check(
                "size_limit_gib",
                settings.size_limit_gib > 0.0f,
                std::format("expected a positive size, got {}", settings.size_limit_gib));
            if (auto failure = tile_cache.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
            return settings;
        }

        result<ui_settings> read_ui(const yaml_reading::reader& reader, const YAML::Node& root)
        {
            ui_settings settings;
            section ui{ reader, root["ui"], "ui" };
            ui.read("last_world", settings.last_used.world);
            const YAML::Node last_hosts = ui.given("last_hosts");
            if (!ui.failed() && is_given(last_hosts))
            {
                const std::string path = ui.path_of("last_hosts");
                if (auto checked = reader.expect_map(last_hosts, path); !checked)
                {
                    return std::unexpected{ std::move(checked).error() };
                }
                for (const auto& entry : last_hosts)
                {
                    if (!entry.first.IsScalar() || !entry.second.IsScalar())
                    {
                        return std::unexpected{ reader.error_at(entry.first, path, "expected host ids") };
                    }
                    settings.last_used.hosts.insert_or_assign(entry.first.Scalar(), entry.second.Scalar());
                }
            }
            const YAML::Node recent = ui.given("recent_files");
            if (!ui.failed() && is_given(recent))
            {
                auto files = reader.text_sequence(recent, ui.path_of("recent_files"));
                if (!files)
                {
                    return std::unexpected{ std::move(files).error() };
                }
                // Oldest first, so the first entry ends up first; repeats and entries past the cap go
                for (const std::string& file : *files | std::views::reverse)
                {
                    add_recent_file(settings, from_utf8(file));
                }
            }
            if (auto failure = ui.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }

            if (is_given(ui.given("view")))
            {
                // Every category visible, no labels or trails, then what the keys say
                section view = ui.child("view");
                representation::view_toggles toggles;
                toggles.category_visible.fill(true);
                view.read("grid", toggles.grid);
                view.read("axes_gizmo", toggles.axes_gizmo);
                view.read("stale_entities", toggles.stale);
                std::vector<scene::entity_category> hidden;
                std::vector<scene::entity_category> labels;
                std::vector<scene::entity_category> trails;
                read_category_list(view, "hidden", hidden);
                read_category_list(view, "labels", labels);
                read_category_list(view, "trails", trails);
                if (auto failure = view.take_failure())
                {
                    return std::unexpected{ std::move(*failure) };
                }
                for (const scene::entity_category category : hidden)
                {
                    toggles.category_visible[static_cast<std::size_t>(category)] = false;
                }
                for (const scene::entity_category category : labels)
                {
                    toggles.labels[static_cast<std::size_t>(category)] = true;
                }
                for (const scene::entity_category category : trails)
                {
                    toggles.trails[static_cast<std::size_t>(category)] = true;
                }
                settings.view = toggles;
            }
            if (auto failure = ui.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
            return settings;
        }

        // The categories whose entry in `values` is `wanted`, without helper (the representation creates helpers)
        std::vector<scene::entity_category>
            categories_where(const representation::per_category<bool>& values, const bool wanted)
        {
            std::vector<scene::entity_category> categories;
            for (std::size_t index = 0; index < values.size(); ++index)
            {
                const auto category = static_cast<scene::entity_category>(index);
                if (category != scene::entity_category::helper && values[index] == wanted)
                {
                    categories.push_back(category);
                }
            }
            return categories;
        }

        YAML::Node runtime_to_yaml(const runtime_configuration& configuration)
        {
            YAML::Node runtime{ YAML::NodeType::Map };
            runtime["io_threads"] = scalar(static_cast<std::uint64_t>(configuration.io.threads));
            runtime["io_shutdown_timeout_ms"] =
                scalar(static_cast<std::uint64_t>(configuration.io.shutdown_timeout.count()));
            runtime["parallel_workers"] = scalar(static_cast<std::uint64_t>(configuration.parallel.workers));
            runtime["thread_pool_capacity"] = scalar(static_cast<std::uint64_t>(configuration.thread_pool.capacity));
            return runtime;
        }

        YAML::Node logging_to_yaml(const logging_configuration& configuration)
        {
            YAML::Node logging{ YAML::NodeType::Map };
            logging["level"] = scalar(level_name(configuration.default_level));
            if (configuration.file)
            {
                logging["file"] = yaml_reading::path_scalar(*configuration.file);
            }
            logging["console"] = scalar(configuration.console);
            logging["debugger_output"] = scalar(configuration.debugger_output);
            if (!configuration.levels.empty())
            {
                YAML::Node levels = yaml_reading::flow_map();
                for (const auto& [name, level] : configuration.levels)
                {
                    levels[name] = scalar(level_name(level));
                }
                logging["levels"] = levels;
            }
            return logging;
        }

        YAML::Node screenshots_to_yaml(const screenshot_settings& settings)
        {
            YAML::Node screenshots{ YAML::NodeType::Map };
            screenshots["folder"] = yaml_reading::path_scalar(settings.folder);
            YAML::Node custom = yaml_reading::flow_map();
            custom["width"] = scalar(settings.custom.width);
            custom["height"] = scalar(settings.custom.height);
            screenshots["custom"] = custom;
            screenshots["include_debug_view"] = scalar(settings.include_debug_view);
            return screenshots;
        }

        YAML::Node inspection_to_yaml(const inspection_settings& settings)
        {
            YAML::Node inspection{ YAML::NodeType::Map };
            YAML::Node pause_on{ YAML::NodeType::Sequence };
            pause_on.SetStyle(YAML::EmitterStyle::Flow);
            for (const std::string& entry : settings.pause_on)
            {
                pause_on.push_back(scalar(entry));
            }
            inspection["pause_on"] = pause_on;
            inspection["signal_history_limit"] = scalar(settings.signal_history_limit);
            return inspection;
        }

        result<local_processes_configuration>
            read_local_processes(const yaml_reading::reader& reader, const YAML::Node& root)
        {
            local_processes_configuration settings;
            section local{ reader, root["local_processes"], "local_processes" };
            local.check_keys({ "enabled", "world", "driver_host" });
            local.read("enabled", settings.enabled);
            for (const auto& [key, process] : { std::pair{ std::string_view{ "world" }, &settings.world },
                                                std::pair{ std::string_view{ "driver_host" }, &settings.driver_host } })
            {
                section child = local.child(key);
                child.check_keys({ "executable", "configuration" });
                child.read("executable", process->executable);
                child.read("configuration", process->configuration);
                if (auto failure = child.take_failure())
                {
                    return std::unexpected{ std::move(*failure) };
                }
            }
            if (auto failure = local.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
            return settings;
        }

        YAML::Node local_processes_to_yaml(const local_processes_configuration& settings)
        {
            YAML::Node local{ YAML::NodeType::Map };
            local["enabled"] = scalar(settings.enabled);
            for (const auto& [key, process] :
                 { std::pair{ "world", &settings.world }, std::pair{ "driver_host", &settings.driver_host } })
            {
                YAML::Node node = yaml_reading::flow_map();
                node["executable"] = yaml_reading::path_scalar(process->executable);
                node["configuration"] = yaml_reading::path_scalar(process->configuration);
                local[key] = node;
            }
            return local;
        }

        YAML::Node tile_cache_to_yaml(const tile_cache_configuration& settings)
        {
            YAML::Node tile_cache = yaml_reading::flow_map();
            tile_cache["path"] = yaml_reading::path_scalar(settings.path);
            tile_cache["size_limit_gib"] = scalar(settings.size_limit_gib);
            return tile_cache;
        }

        YAML::Node ui_to_yaml(const ui_settings& settings)
        {
            YAML::Node ui{ YAML::NodeType::Map };
            ui["last_world"] = scalar(settings.last_used.world);
            YAML::Node last_hosts = yaml_reading::flow_map();
            for (const auto& [slot, host] : settings.last_used.hosts)
            {
                last_hosts[slot] = scalar(host);
            }
            ui["last_hosts"] = last_hosts;
            YAML::Node recent{ YAML::NodeType::Sequence };
            if (settings.recent_files.empty())
            {
                recent.SetStyle(YAML::EmitterStyle::Flow); // "recent_files: []" on one line
            }
            for (const std::filesystem::path& file : settings.recent_files)
            {
                recent.push_back(yaml_reading::path_scalar(file));
            }
            ui["recent_files"] = recent;
            if (settings.view)
            {
                const representation::view_toggles& toggles = *settings.view;
                YAML::Node view = yaml_reading::flow_map();
                view["grid"] = scalar(toggles.grid);
                view["axes_gizmo"] = scalar(toggles.axes_gizmo);
                view["hidden"] = category_list_to_yaml(categories_where(toggles.category_visible, false));
                view["labels"] = category_list_to_yaml(categories_where(toggles.labels, true));
                view["trails"] = category_list_to_yaml(categories_where(toggles.trails, true));
                view["stale_entities"] = scalar(toggles.stale);
                ui["view"] = view;
            }
            return ui;
        }
    } // namespace

    bool same_recent_file(const std::filesystem::path& left, const std::filesystem::path& right)
    {
        const auto folded = [](const std::filesystem::path& path)
        {
            std::wstring text = path.lexically_normal().generic_wstring();
            std::ranges::transform(
                text, text.begin(), [](const wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            return text;
        };
        return folded(left) == folded(right);
    }

    void add_recent_file(ui_settings& settings, const std::filesystem::path& file)
    {
        if (file.empty())
        {
            return;
        }
        std::erase_if(
            settings.recent_files, [&](const std::filesystem::path& recent) { return same_recent_file(recent, file); });
        settings.recent_files.insert(settings.recent_files.begin(), file);
        if (settings.recent_files.size() > ui_settings::maximum_recent_files)
        {
            settings.recent_files.resize(ui_settings::maximum_recent_files);
        }
    }

    bool operator==(const raw_section& left, const raw_section& right)
    {
        const bool left_given = is_given(left.node);
        if (left_given != is_given(right.node))
        {
            return false;
        }
        return !left_given || YAML::Dump(left.node) == YAML::Dump(right.node);
    }

    bool operator==(const workbench_configuration& left, const workbench_configuration& right)
    {
        return equal(left.runtime, right.runtime) && left.render == right.render &&
               left.representation == right.representation && left.screenshots == right.screenshots &&
               left.inspection == right.inspection && left.tile_cache == right.tile_cache &&
               left.local_processes == right.local_processes && left.lockstep == right.lockstep &&
               left.zenoh == right.zenoh && left.ui == right.ui && left.unknown_sections == right.unknown_sections;
    }

    result<workbench_configuration>
        parse_workbench_configuration(const std::string_view yaml_text, const std::string_view source_name)
    {
        workbench_configuration configuration;

        // The runtime and logging sections, with the library's own parser (14 §3)
        auto runtime = runtime_configuration::parse(yaml_text);
        if (!runtime)
        {
            return std::unexpected{ with_source(std::move(runtime).error(), source_name) };
        }
        configuration.runtime = std::move(*runtime);

        const yaml_reading::reader reader;
        try
        {
            // runtime_configuration::parse has already rejected text that isn't YAML, or isn't a mapping
            const YAML::Node root = YAML::Load(std::string{ yaml_text });
            if (!root.IsMap())
            {
                return configuration;
            }

            auto render = parse_render_settings(root["render"]);
            if (!render)
            {
                return std::unexpected{ with_source(std::move(render).error(), source_name) };
            }
            configuration.render = std::move(*render);

            auto representation = parse_representation_settings(root["representation"]);
            if (!representation)
            {
                return std::unexpected{ with_source(std::move(representation).error(), source_name) };
            }
            configuration.representation = std::move(*representation);

            auto screenshots = read_screenshots(reader, root);
            if (!screenshots)
            {
                return std::unexpected{ with_source(std::move(screenshots).error(), source_name) };
            }
            configuration.screenshots = std::move(*screenshots);

            auto inspection = read_inspection(reader, root);
            if (!inspection)
            {
                return std::unexpected{ with_source(std::move(inspection).error(), source_name) };
            }
            configuration.inspection = std::move(*inspection);

            auto tile_cache = read_tile_cache(reader, root);
            if (!tile_cache)
            {
                return std::unexpected{ with_source(std::move(tile_cache).error(), source_name) };
            }
            configuration.tile_cache = std::move(*tile_cache);

            auto local_processes = read_local_processes(reader, root);
            if (!local_processes)
            {
                return std::unexpected{ with_source(std::move(local_processes).error(), source_name) };
            }
            configuration.local_processes = std::move(*local_processes);

            auto lockstep = read_raw_section(reader, root, "lockstep");
            if (!lockstep)
            {
                return std::unexpected{ with_source(std::move(lockstep).error(), source_name) };
            }
            configuration.lockstep = std::move(*lockstep);

            auto zenoh = read_raw_section(reader, root, "zenoh");
            if (!zenoh)
            {
                return std::unexpected{ with_source(std::move(zenoh).error(), source_name) };
            }
            configuration.zenoh = std::move(*zenoh);
            auto network = network::parse_session_configuration(yaml_text);
            if (!network)
            {
                return std::unexpected{ with_source(std::move(network).error(), source_name) };
            }
            configuration.network = std::move(*network);

            auto ui = read_ui(reader, root);
            if (!ui)
            {
                return std::unexpected{ with_source(std::move(ui).error(), source_name) };
            }
            configuration.ui = std::move(*ui);

            for (const auto& entry : root)
            {
                if (!entry.first.IsScalar())
                {
                    return std::unexpected{
                        with_source(reader.error_at(entry.first, "", "expected a section name"), source_name),
                    };
                }
                if (std::ranges::contains(known_sections, std::string_view{ entry.first.Scalar() }))
                {
                    continue;
                }
                if (!is_given(configuration.unknown_sections.node))
                {
                    configuration.unknown_sections.node = YAML::Node{ YAML::NodeType::Map };
                }
                configuration.unknown_sections.node[entry.first.Scalar()] = YAML::Clone(entry.second);
            }
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected{ with_source(reader.error_at(exception.mark, "", exception.msg), source_name) };
        }
        return configuration;
    }

    std::string to_yaml_text(const workbench_configuration& configuration)
    {
        YAML::Node root{ YAML::NodeType::Map };
        root["runtime"] = runtime_to_yaml(configuration.runtime);
        root["logging"] = logging_to_yaml(configuration.runtime.logging);
        root["render"] = to_yaml(configuration.render);
        root["representation"] = to_yaml(configuration.representation);
        root["screenshots"] = screenshots_to_yaml(configuration.screenshots);
        root["inspection"] = inspection_to_yaml(configuration.inspection);
        root["tile_cache"] = tile_cache_to_yaml(configuration.tile_cache);
        root["local_processes"] = local_processes_to_yaml(configuration.local_processes);
        if (is_given(configuration.lockstep.node))
        {
            root["lockstep"] = configuration.lockstep.node;
        }
        if (is_given(configuration.zenoh.node))
        {
            root["zenoh"] = configuration.zenoh.node;
        }
        root["ui"] = ui_to_yaml(configuration.ui);
        if (configuration.unknown_sections.node.IsMap())
        {
            for (const auto& entry : configuration.unknown_sections.node)
            {
                root[entry.first.Scalar()] = entry.second;
            }
        }

        YAML::Emitter emitter;
        emitter << YAML::Comment(
                       "Avis Workbench configuration. The Workbench rewrites this file: comments aren't kept.")
                << YAML::Newline << root;
        std::string text{ emitter.c_str(), emitter.size() };
        text += '\n';
        return text;
    }

    result<void>
        save_workbench_configuration(const workbench_configuration& configuration, const std::filesystem::path& path)
    {
        const std::string text = to_yaml_text(configuration);

        std::error_code code;
        if (path.has_parent_path())
        {
            std::filesystem::create_directories(path.parent_path(), code);
            if (code)
            {
                return std::unexpected{ io_failure(code, "could not create the directory of", path) };
            }
        }

        // Written next to the file and renamed over it, so a failed write never leaves a half-written configuration
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        {
            std::ofstream file{ temporary, std::ios::binary | std::ios::trunc };
            if (!file)
            {
                return std::unexpected{ io::make_error(
                    io::error_kind::system_error, std::format("could not open {} for writing", utf8(temporary))) };
            }
            file.write(text.data(), static_cast<std::streamsize>(text.size()));
            file.flush();
            if (!file)
            {
                file.close();
                std::filesystem::remove(temporary, code);
                return std::unexpected{
                    io::make_error(io::error_kind::system_error, std::format("could not write {}", utf8(temporary))),
                };
            }
        }
        std::filesystem::rename(temporary, path, code);
        if (code)
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return std::unexpected{ io_failure(code, "could not replace", path) };
        }
        return {};
    }

    result<loaded_configuration> load_workbench_configuration(const std::filesystem::path& path)
    {
        std::error_code code;
        const bool exists = std::filesystem::exists(path, code);
        if (code)
        {
            return std::unexpected{ io_failure(code, "could not check", path) };
        }

        loaded_configuration loaded;
        if (!exists)
        {
            loaded.created = true;
            if (auto saved = save_workbench_configuration(loaded.configuration, path); !saved)
            {
                loaded.save_failure = std::move(saved).error();
            }
            return loaded;
        }

        std::ifstream file{ path, std::ios::binary };
        if (!file)
        {
            return std::unexpected{
                io::make_error(io::error_kind::system_error, std::format("could not open {}", utf8(path))),
            };
        }
        const std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
        if (file.bad())
        {
            return std::unexpected{
                io::make_error(io::error_kind::system_error, std::format("could not read {}", utf8(path))),
            };
        }

        auto configuration = parse_workbench_configuration(text, utf8(path));
        if (!configuration)
        {
            return std::unexpected{ std::move(configuration).error() };
        }
        loaded.configuration = std::move(*configuration);
        return loaded;
    }

    std::filesystem::path default_configuration_path(const std::filesystem::path& executable_directory)
    {
        return executable_directory / default_configuration_file_name;
    }

    std::filesystem::path resolve_log_file(
        const workbench_configuration& configuration, const std::filesystem::path& executable_directory)
    {
        const std::optional<std::filesystem::path>& file = configuration.runtime.logging.file;
        if (!file || file->empty())
        {
            return executable_directory / default_log_file_name;
        }
        return file->is_absolute() ? *file : executable_directory / *file;
    }

    std::filesystem::path
        resolve_local_path(const std::filesystem::path& path, const std::filesystem::path& executable_directory)
    {
        if (path.empty() || path.is_absolute())
        {
            return path;
        }
        return executable_directory / path;
    }

    std::filesystem::path resolve_tile_cache(
        const workbench_configuration& configuration, const std::filesystem::path& executable_directory)
    {
        const std::filesystem::path& path = configuration.tile_cache.path;
        if (path.empty())
        {
            return executable_directory / "tile_cache";
        }
        return path.is_absolute() ? path : executable_directory / path;
    }
} // namespace avis::workbench::configuration
