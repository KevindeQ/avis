#include "simulation/run_file_model.h"

#include "avis/io/file_operations.h"
#include "avis/log.h"
#include "avis/simulation/run_files_save.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/threading/parallel_helpers.h"

#include <algorithm>
#include <format>
#include <span>
#include <string>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        constexpr const char* logger_name = "workbench";

        namespace sim = avis::simulation;
    } // namespace

    run_file_model::run_file_model(io::io_context& io) : io_{ io }, document_{ sim::run_document::new_run() } {}

    bool run_file_model::dirty() const
    {
        return std::ranges::any_of(document_.tabs(), [](const sim::document_tab& tab) { return tab.state.dirty; });
    }

    void run_file_model::set_editing_allowed(sim::run_document::editing_predicate predicate)
    {
        editing_allowed_ = std::move(predicate);
        document_.set_editing_allowed(editing_allowed_);
    }

    void run_file_model::replace(sim::run_document document)
    {
        document_ = std::move(document);
        document_.set_editing_allowed(editing_allowed_);
        load_problems_.clear();
        last_autosave_.reset();
    }

    void run_file_model::new_run()
    {
        replace(sim::run_document::new_run());
    }

    result<void> run_file_model::open(const std::filesystem::path& path)
    {
        result<sim::run_files> loaded =
            threading::sync_wait_result(sim::load_run(io_, std::filesystem::absolute(path).lexically_normal()));
        if (!loaded)
        {
            return std::unexpected{ std::move(loaded.error()) };
        }
        replace(sim::run_document::from_load(std::move(*loaded)));
        return {};
    }

    result<void> run_file_model::revert()
    {
        if (scenario_path().empty())
        {
            return std::unexpected{ make_error(generic_error_kind::logic_error, "the run was never saved") };
        }
        const std::filesystem::path path = scenario_path();
        return open(path);
    }

    void run_file_model::name_new_files()
    {
        const std::filesystem::path& scenario = scenario_path();
        if (scenario.empty())
        {
            return;
        }
        const std::filesystem::path folder = scenario.parent_path();
        const std::string stem = scenario.stem().string();
        for (const sim::document_tab& tab : document_.tabs())
        {
            if (!tab.path.empty())
            {
                continue;
            }
            switch (tab.file.kind)
            {
            case sim::run_file_kind::scenario:
                break;
            case sim::run_file_kind::world_setup:
                (void)document_.set_path(tab.file, folder / (stem + ".world.yaml"));
                break;
            case sim::run_file_kind::host_setup:
                {
                    const auto& hosts = document_.files().hosts;
                    const std::string id = tab.file.host < hosts.size() && !hosts[tab.file.host].id.empty() ?
                                               hosts[tab.file.host].id :
                                               std::format("host-{}", tab.file.host);
                    (void)document_.set_path(tab.file, folder / (id + ".host.yaml"));
                    break;
                }
            }
        }
    }

    result<void> run_file_model::save()
    {
        if (scenario_path().empty())
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration, "the scenario has no file yet: use Save As") };
        }
        name_new_files();
        const std::uint64_t at = document_.revision();
        result<sim::run_files> saved = threading::sync_wait_result(sim::save_run(io_, document_.files()));
        if (!saved)
        {
            return std::unexpected{ std::move(saved.error()) };
        }
        return document_.apply_save(std::move(*saved), at);
    }

    result<void> run_file_model::save_as(const sim::document_file file, const std::filesystem::path& path)
    {
        if (auto moved = document_.set_path(file, path); !moved)
        {
            return moved;
        }
        return save();
    }

    result<void> run_file_model::export_to(const std::filesystem::path& directory)
    {
        result<sim::run_files> exported =
            threading::sync_wait_result(sim::export_run(io_, document_.files(), std::filesystem::absolute(directory)));
        if (!exported)
        {
            return std::unexpected{ std::move(exported.error()) };
        }
        return {};
    }

    std::vector<sim::pin_status> run_file_model::changed_files() const
    {
        std::vector<sim::pin_status> pins = sim::check_pins(document_.files());
        std::erase_if(pins, [](const sim::pin_status& pin) { return pin.state != sim::pin_state::changed; });
        return pins;
    }

    bool run_file_model::changes_pending() const
    {
        return sim::has_changed_pins(sim::check_pins(document_.files()));
    }

    std::size_t run_file_model::accept_changes()
    {
        return document_.accept_changes();
    }

    std::optional<std::string> run_file_model::start_refusal() const
    {
        if (!document_.files().scenario_file.parsed.value)
        {
            return "the scenario didn't parse: see Problems";
        }
        if (changes_pending())
        {
            return "files of the run changed since they were pinned: accept the changes in the run editor first";
        }
        const std::vector<sim::diagnostic> local = sim::validate_local(document_.files());
        if (const std::size_t errors = sim::count(local, sim::diagnostic_severity::error); errors > 0)
        {
            return std::format("the run has {} error{}: see Problems", errors, errors == 1 ? "" : "s");
        }
        return std::nullopt;
    }

    bool run_file_model::autosave_due(const clock::time_point now) const
    {
        if (!last_autosave_)
        {
            return false;
        }
        return now - *last_autosave_ >= autosave_interval;
    }

    std::vector<std::filesystem::path> run_file_model::autosave(const clock::time_point now)
    {
        last_autosave_ = now;
        std::vector<std::filesystem::path> written;
        const sim::run_files& run = document_.files();
        for (const sim::document_tab& tab : document_.tabs())
        {
            if (!tab.state.dirty || tab.path.empty())
            {
                continue;
            }
            std::string text;
            switch (tab.file.kind)
            {
            case sim::run_file_kind::scenario:
                if (run.scenario_file.parsed.value)
                {
                    text = sim::format_scenario(*run.scenario_file.parsed.value);
                }
                break;
            case sim::run_file_kind::world_setup:
                if (run.world_file && run.world_file->parsed.value)
                {
                    text = sim::format_world_setup(*run.world_file->parsed.value);
                }
                break;
            case sim::run_file_kind::host_setup:
                if (tab.file.host < run.hosts.size() && run.hosts[tab.file.host].setup.parsed.value)
                {
                    text = sim::format_host_setup(*run.hosts[tab.file.host].setup.parsed.value);
                }
                break;
            }
            if (text.empty())
            {
                continue;
            }
            const std::filesystem::path target = sim::autosave_path(tab.path);
            const auto bytes = std::as_bytes(std::span{ text });
            if (result<void> done = threading::sync_wait_result(io::write_file(io_, target, bytes)); !done)
            {
                log::get(logger_name)->warn("autosave: {} couldn't be written: {}", target.string(), done.error());
                continue;
            }
            written.push_back(target);
        }
        return written;
    }

    void run_file_model::set_catalogues(
        std::optional<sim::world_catalogue> world, std::vector<sim::host_catalogue> hosts)
    {
        world_catalogue_ = std::move(world);
        host_catalogues_ = std::move(hosts);
    }

    void run_file_model::set_load_problems(std::vector<sim::diagnostic> problems)
    {
        load_problems_ = std::move(problems);
    }

    void run_file_model::edited()
    {
        load_problems_.clear();
        if (!last_autosave_)
        {
            // The interval starts with the first edit
            last_autosave_ = clock::now();
        }
    }

    std::vector<sim::diagnostic> run_file_model::problems() const
    {
        std::vector<sim::diagnostic> out = document_.files().diagnostics;
        std::vector<sim::diagnostic> local = sim::validate_local(document_.files());
        out.insert(out.end(), local.begin(), local.end());
        if (world_catalogue_)
        {
            std::vector<sim::diagnostic> catalogue =
                sim::validate_against_catalogues(document_.files(), *world_catalogue_, host_catalogues_);
            out.insert(out.end(), catalogue.begin(), catalogue.end());
        }
        out.insert(out.end(), load_problems_.begin(), load_problems_.end());
        // validate_local reports what load_run did not; a parse error found twice is shown once
        std::vector<sim::diagnostic> unique;
        for (sim::diagnostic& d : out)
        {
            if (std::ranges::find(unique, d) == unique.end())
            {
                unique.push_back(std::move(d));
            }
        }
        return unique;
    }
} // namespace avis::workbench::simulation
