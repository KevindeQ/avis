// The run the Workbench edits (docs/design/04-scenario-and-dataset.md §2.7, docs/tasks/15-scenario.md §15.10)

#include "avis/simulation/run_document.h"

#include "avis/simulation/run_file_hash.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <string_view>
#include <utility>

namespace avis::simulation
{
    namespace
    {
        avis::error refused(std::string message)
        {
            return make_error(generic_error_kind::logic_error, std::move(message));
        }

        template<typename Container>
        result<typename Container::value_type*>
            element(Container& items, const std::size_t index, const std::string_view what)
        {
            if (index >= items.size())
            {
                return std::unexpected{ refused(std::format("there is no {} {} (of {})", what, index, items.size())) };
            }
            return &items[index];
        }

        template<typename Container>
        result<void> insert_at(
            Container& items,
            const std::size_t index,
            typename Container::value_type value,
            const std::string_view what)
        {
            if (index > items.size())
            {
                return std::unexpected{ refused(
                    std::format("can't add a {} at {} (of {})", what, index, items.size())) };
            }
            items.insert(items.begin() + static_cast<std::ptrdiff_t>(index), std::move(value));
            return {};
        }

        template<typename Container>
        result<typename Container::value_type>
            erase_at(Container& items, const std::size_t index, const std::string_view what)
        {
            if (index >= items.size())
            {
                return std::unexpected{ refused(std::format("there is no {} {} (of {})", what, index, items.size())) };
            }
            auto removed = std::move(items[index]);
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(index));
            return removed;
        }

        bool same_setup(const loaded_host& a, const loaded_host& b)
        {
            return !a.setup.path.empty() && a.setup.path == b.setup.path;
        }

        std::filesystem::path resolve(const std::filesystem::path& containing_file, const std::string_view written)
        {
            if (written.empty())
            {
                return {};
            }
            const std::filesystem::path relative{ std::u8string{ written.begin(), written.end() } };
            return (containing_file.parent_path() / relative).lexically_normal();
        }

        // How a file at `target` is written in a file at `containing_file`: relative to its folder when it can be
        std::string reference_text(const std::filesystem::path& target, const std::filesystem::path& containing_file)
        {
            const std::filesystem::path absolute_target = std::filesystem::absolute(target).lexically_normal();
            const std::filesystem::path folder =
                std::filesystem::absolute(containing_file).lexically_normal().parent_path();
            std::filesystem::path relative = absolute_target.lexically_relative(folder);
            if (relative.empty())
            {
                relative = absolute_target;
            }
            const std::u8string text = relative.generic_u8string();
            return std::string{ text.begin(), text.end() };
        }
    } // namespace

    run_document run_document::new_run()
    {
        run_document document;
        document.run_.scenario_file.parsed.value = scenario{};
        document.run_.world_file.emplace().parsed.value = world_setup{};
        // Never saved: Save has something to write
        document.scenario_state_.dirty = true;
        document.world_state_.dirty = true;
        return document;
    }

    run_document run_document::from_load(run_files run)
    {
        run_document document;
        document.run_ = std::move(run);
        document.host_states_.resize(document.run_.hosts.size());
        return document;
    }

    void run_document::set_editing_allowed(editing_predicate predicate)
    {
        editing_allowed_ = std::move(predicate);
    }

    bool run_document::editing_allowed() const
    {
        return !editing_allowed_ || editing_allowed_();
    }

    std::vector<document_tab> run_document::tabs() const
    {
        std::vector<document_tab> out;
        out.push_back(
            { .file = { run_file_kind::scenario }, .path = run_.scenario_file.path, .state = scenario_state_ });
        out.push_back(
            {
                .file = { run_file_kind::world_setup },
                .path = run_.world_file ? run_.world_file->path : std::filesystem::path{},
                .state = world_state_,
            });
        for (std::size_t i = 0; i < run_.hosts.size(); ++i)
        {
            const bool seen = std::ranges::any_of(
                out,
                [&](const document_tab& tab)
                {
                    return tab.file.kind == run_file_kind::host_setup &&
                           same_setup(run_.hosts[tab.file.host], run_.hosts[i]);
                });
            if (seen)
            {
                for (document_tab& tab : out)
                {
                    if (tab.file.kind == run_file_kind::host_setup &&
                        same_setup(run_.hosts[tab.file.host], run_.hosts[i]))
                    {
                        tab.hosts.push_back(i);
                    }
                }
                continue;
            }
            out.push_back(
                {
                    .file = { run_file_kind::host_setup, i },
                    .path = run_.hosts[i].setup.path,
                    .state = host_states_[i],
                    .hosts = { i },
                });
        }
        return out;
    }

    std::optional<file_state> run_document::state(const document_file file) const
    {
        switch (file.kind)
        {
        case run_file_kind::scenario:
            return scenario_state_;
        case run_file_kind::world_setup:
            return world_state_;
        case run_file_kind::host_setup:
            if (file.host < host_states_.size())
            {
                return host_states_[file.host];
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    void run_document::mark_saved(const document_file file)
    {
        switch (file.kind)
        {
        case run_file_kind::scenario:
            scenario_state_.dirty = false;
            return;
        case run_file_kind::world_setup:
            world_state_.dirty = false;
            return;
        case run_file_kind::host_setup:
            if (file.host >= run_.hosts.size())
            {
                return;
            }
            for (std::size_t i = 0; i < run_.hosts.size(); ++i)
            {
                if (i == file.host || same_setup(run_.hosts[i], run_.hosts[file.host]))
                {
                    host_states_[i].dirty = false;
                }
            }
            return;
        }
    }

    result<void> run_document::apply_save(run_files saved, const std::uint64_t at)
    {
        if (at != revision_)
        {
            return std::unexpected{ refused("the run was edited while it was being saved") };
        }
        if (saved.hosts.size() != run_.hosts.size())
        {
            return std::unexpected{ refused(
                std::format("the saved run has {} hosts and the document {}", saved.hosts.size(), run_.hosts.size())) };
        }
        run_ = std::move(saved);
        mark_saved({ run_file_kind::scenario });
        mark_saved({ run_file_kind::world_setup });
        for (file_state& host : host_states_)
        {
            host.dirty = false;
        }
        return {};
    }

    std::size_t run_document::accept_changes()
    {
        const std::vector<pin_status> before = check_pins(run_);
        const std::size_t accepted = simulation::accept_changes(run_);
        if (accepted == 0)
        {
            return 0;
        }
        // The pins' files: the scenario holds the setups' pins, a host setup its meshes'
        for (const pin_status& pin : before)
        {
            if (pin.state != pin_state::changed && pin.state != pin_state::unpinned)
            {
                continue;
            }
            if (pin.path.starts_with("world.") || pin.path.starts_with("hosts["))
            {
                touch(scenario_state_);
                continue;
            }
            for (std::size_t i = 0; i < run_.hosts.size(); ++i)
            {
                if (pin.path.starts_with(run_.hosts[i].id + "."))
                {
                    for (std::size_t j = 0; j < run_.hosts.size(); ++j)
                    {
                        if (j == i || same_setup(run_.hosts[i], run_.hosts[j]))
                        {
                            touch(host_states_[j]);
                        }
                    }
                    // Its own hash changes when it's written: the scenario's pin follows (15.6)
                    touch(scenario_state_);
                    break;
                }
            }
        }
        return accepted;
    }

    result<void> run_document::set_path(const document_file file, const std::filesystem::path& path)
    {
        if (path.empty())
        {
            return std::unexpected{ refused("a file needs a path to be saved") };
        }
        const std::filesystem::path target = std::filesystem::absolute(path).lexically_normal();
        scenario* const s = run_.scenario_file.parsed.value ? &*run_.scenario_file.parsed.value : nullptr;
        switch (file.kind)
        {
        case run_file_kind::scenario:
            {
                run_.scenario_file.path = target;
                run_.scenario_file.text.clear();
                if (s != nullptr)
                {
                    if (run_.world_file && !run_.world_file->path.empty())
                    {
                        s->world.path = reference_text(run_.world_file->path, target);
                    }
                    for (std::size_t i = 0; i < std::min(s->hosts.size(), run_.hosts.size()); ++i)
                    {
                        if (!run_.hosts[i].setup.path.empty())
                        {
                            s->hosts[i].setup.path = reference_text(run_.hosts[i].setup.path, target);
                        }
                    }
                }
                touch(scenario_state_);
                return {};
            }
        case run_file_kind::world_setup:
            if (!run_.world_file)
            {
                return std::unexpected{ refused("the run has no world setup") };
            }
            run_.world_file->path = target;
            run_.world_file->text.clear();
            if (s != nullptr && !run_.scenario_file.path.empty())
            {
                s->world.path = reference_text(target, run_.scenario_file.path);
            }
            touch(world_state_);
            touch(scenario_state_);
            return {};
        case run_file_kind::host_setup:
            {
                if (file.host >= run_.hosts.size())
                {
                    return std::unexpected{ refused(
                        std::format("there is no host {} (of {})", file.host, run_.hosts.size())) };
                }
                const loaded_host first = run_.hosts[file.host];
                for (std::size_t i = 0; i < run_.hosts.size(); ++i)
                {
                    if (i != file.host && !same_setup(first, run_.hosts[i]))
                    {
                        continue;
                    }
                    loaded_host& host = run_.hosts[i];
                    host.setup.path = target;
                    host.setup.text.clear();
                    if (host.setup.parsed.value)
                    {
                        vehicle_files& vehicle = host.setup.parsed.value->vehicle;
                        if (!host.contact_mesh.path.empty())
                        {
                            vehicle.contact_mesh.path = reference_text(host.contact_mesh.path, target);
                        }
                        if (host.display_model && vehicle.display_model && !host.display_model->path.empty())
                        {
                            vehicle.display_model->path = reference_text(host.display_model->path, target);
                        }
                    }
                    if (s != nullptr && i < s->hosts.size() && !run_.scenario_file.path.empty())
                    {
                        s->hosts[i].setup.path = reference_text(target, run_.scenario_file.path);
                    }
                    touch(host_states_[i]);
                }
                touch(scenario_state_);
                return {};
            }
        }
        return std::unexpected{ refused("unknown file kind") };
    }

    // --- Helpers ---

    result<void> run_document::check_editing(const bool presentation) const
    {
        if (!presentation && !editing_allowed())
        {
            return std::unexpected{ refused("the run can be edited only while the simulation is stopped") };
        }
        return {};
    }

    result<scenario*> run_document::scenario_value(const bool presentation)
    {
        if (auto allowed = check_editing(presentation); !allowed)
        {
            return std::unexpected{ std::move(allowed.error()) };
        }
        if (!run_.scenario_file.parsed.value)
        {
            return std::unexpected{ refused("the scenario has no value to edit (it didn't parse)") };
        }
        return &*run_.scenario_file.parsed.value;
    }

    result<world_setup*> run_document::world_value()
    {
        if (auto allowed = check_editing(false); !allowed)
        {
            return std::unexpected{ std::move(allowed.error()) };
        }
        if (!run_.world_file || !run_.world_file->parsed.value)
        {
            return std::unexpected{ refused("the world setup has no value to edit (it didn't parse)") };
        }
        return &*run_.world_file->parsed.value;
    }

    result<std::vector<std::size_t>> run_document::host_files(const std::size_t host)
    {
        if (auto allowed = check_editing(false); !allowed)
        {
            return std::unexpected{ std::move(allowed.error()) };
        }
        if (host >= run_.hosts.size())
        {
            return std::unexpected{ refused(std::format("there is no host {} (of {})", host, run_.hosts.size())) };
        }
        if (!run_.hosts[host].setup.parsed.value)
        {
            return std::unexpected{ refused(
                std::format("the host setup of '{}' has no value to edit (it didn't parse)", run_.hosts[host].id)) };
        }
        std::vector<std::size_t> hosts{ host };
        for (std::size_t i = 0; i < run_.hosts.size(); ++i)
        {
            if (i != host && same_setup(run_.hosts[i], run_.hosts[host]) && run_.hosts[i].setup.parsed.value)
            {
                hosts.push_back(i);
            }
        }
        return hosts;
    }

    void run_document::touch(file_state& state) noexcept
    {
        state.dirty = true;
        ++state.revision;
        ++revision_;
    }

    // access(file value) -> result<V*>: the field to set
    template<typename V, typename Access>
    result<V> run_document::edit_scenario(V value, Access access, const bool presentation)
    {
        result<scenario*> s = scenario_value(presentation);
        if (!s)
        {
            return std::unexpected{ std::move(s.error()) };
        }
        result<V*> field = access(**s);
        if (!field)
        {
            return std::unexpected{ std::move(field.error()) };
        }
        V previous = std::exchange(**field, std::move(value));
        touch(scenario_state_);
        return previous;
    }

    template<typename V, typename Access>
    result<V> run_document::edit_world(V value, Access access)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        result<V*> field = access(**w);
        if (!field)
        {
            return std::unexpected{ std::move(field.error()) };
        }
        V previous = std::exchange(**field, std::move(value));
        touch(world_state_);
        return previous;
    }

    // The same edit on every host sharing the host setup, checked on the first before any changes
    template<typename V, typename Access>
    result<V> run_document::edit_host_setup(const std::size_t host, V value, Access access)
    {
        result<std::vector<std::size_t>> hosts = host_files(host);
        if (!hosts)
        {
            return std::unexpected{ std::move(hosts.error()) };
        }
        result<V*> field = access(*run_.hosts[host].setup.parsed.value);
        if (!field)
        {
            return std::unexpected{ std::move(field.error()) };
        }
        for (const std::size_t i : *hosts | std::views::drop(1))
        {
            if (result<V*> shared = access(*run_.hosts[i].setup.parsed.value))
            {
                **shared = value;
            }
        }
        V previous = std::exchange(**field, std::move(value));
        for (const std::size_t i : *hosts)
        {
            host_states_[i].dirty = true;
            ++host_states_[i].revision;
        }
        ++revision_;
        return previous;
    }

    namespace
    {
        template<typename T>
        auto field_of(T& field)
        {
            return result<T*>{ &field };
        }

        auto host_of(scenario& s, const std::size_t host)
        {
            return element(s.hosts, host, "host");
        }

        auto sensor_of(host_setup& setup, const std::size_t index)
        {
            return element(setup.sensors, index, "sensor");
        }
    } // namespace

    // --- Scenario ---

    result<std::string> run_document::set_scenario_name(std::string value)
    {
        return edit_scenario(std::move(value), [](scenario& s) { return field_of(s.name); });
    }

    result<std::string> run_document::set_scenario_description(std::string value)
    {
        return edit_scenario(std::move(value), [](scenario& s) { return field_of(s.description); });
    }

    result<simulation_duration> run_document::set_timestep(const simulation_duration value)
    {
        return edit_scenario(value, [](scenario& s) { return field_of(s.simulation.timestep); });
    }

    result<std::uint64_t> run_document::set_random_seed(const std::uint64_t value)
    {
        return edit_scenario(value, [](scenario& s) { return field_of(s.simulation.random_seed); });
    }

    result<std::variant<recorded_duration, simulation_duration>>
        run_document::set_duration(std::variant<recorded_duration, simulation_duration> value)
    {
        return edit_scenario(std::move(value), [](scenario& s) { return field_of(s.simulation.duration); });
    }

    result<double> run_document::set_time_scale(const double value)
    {
        return edit_scenario(value, [](scenario& s) { return field_of(s.simulation.time_scale); });
    }

    result<document_world> run_document::set_world(document_world value)
    {
        result<scenario*> s = scenario_value(false);
        if (!s)
        {
            return std::unexpected{ std::move(s.error()) };
        }
        document_world previous{
            .reference = std::exchange((*s)->world, std::move(value.reference)),
            .file = std::exchange(run_.world_file, std::move(value.file)),
            .state = std::exchange(world_state_, value.state),
        };
        touch(scenario_state_);
        return previous;
    }

    result<void> run_document::add_host(const std::size_t index, host_entry entry)
    {
        document_host host{ .files = {} };
        const auto shared = std::ranges::find_if(
            run_.hosts,
            [&](const loaded_host& h)
            {
                return !entry.setup.path.empty() && h.setup.path == resolve(run_.scenario_file.path, entry.setup.path);
            });
        if (shared != run_.hosts.end())
        {
            host.files = *shared;
            host.state = host_states_[static_cast<std::size_t>(std::distance(run_.hosts.begin(), shared))];
        }
        else
        {
            host.files.setup.path = resolve(run_.scenario_file.path, entry.setup.path);
            host.files.setup.parsed.value = host_setup{};
            host.state.dirty = true; // never saved
        }
        host.files.id = entry.id;
        host.entry = std::move(entry);
        return add_host(index, std::move(host));
    }

    result<void> run_document::add_host(const std::size_t index, document_host host)
    {
        result<scenario*> s = scenario_value(false);
        if (!s)
        {
            return std::unexpected{ std::move(s.error()) };
        }
        if (index > (*s)->hosts.size())
        {
            return std::unexpected{ refused(std::format("can't add a host at {} (of {})", index, (*s)->hosts.size())) };
        }
        const auto at = static_cast<std::ptrdiff_t>(index);
        (*s)->hosts.insert((*s)->hosts.begin() + at, std::move(host.entry));
        run_.hosts.insert(run_.hosts.begin() + at, std::move(host.files));
        host_states_.insert(host_states_.begin() + at, host.state);
        touch(scenario_state_);
        return {};
    }

    result<document_host> run_document::remove_host(const std::size_t index)
    {
        result<scenario*> s = scenario_value(false);
        if (!s)
        {
            return std::unexpected{ std::move(s.error()) };
        }
        if (index >= (*s)->hosts.size() || index >= run_.hosts.size())
        {
            return std::unexpected{ refused(std::format("there is no host {} (of {})", index, (*s)->hosts.size())) };
        }
        const auto at = static_cast<std::ptrdiff_t>(index);
        document_host removed{
            .entry = std::move((*s)->hosts[index]),
            .files = std::move(run_.hosts[index]),
            .state = host_states_[index],
        };
        (*s)->hosts.erase((*s)->hosts.begin() + at);
        run_.hosts.erase(run_.hosts.begin() + at);
        host_states_.erase(host_states_.begin() + at);
        touch(scenario_state_);
        return removed;
    }

    result<host_rename> run_document::set_host_id(const std::size_t host, std::string value)
    {
        const std::string id = value;
        result<std::string> previous = edit_scenario(
            std::move(value),
            [host](scenario& s) -> result<std::string*>
            {
                result<host_entry*> entry = host_of(s, host);
                if (!entry)
                {
                    return std::unexpected{ std::move(entry.error()) };
                }
                return &(*entry)->id;
            });
        if (!previous)
        {
            return std::unexpected{ std::move(previous.error()) };
        }
        if (host < run_.hosts.size())
        {
            run_.hosts[host].id = id;
        }
        return host_rename{ .previous = *previous, .binding_changed = *previous != id };
    }

    result<std::string> run_document::set_host_spawn(const std::size_t host, std::string value)
    {
        return edit_scenario(
            std::move(value),
            [host](scenario& s) -> result<std::string*>
            {
                result<host_entry*> entry = host_of(s, host);
                if (!entry)
                {
                    return std::unexpected{ std::move(entry.error()) };
                }
                return &(*entry)->spawn;
            });
    }

    result<std::optional<std::string>>
        run_document::set_host_route(const std::size_t host, std::optional<std::string> value)
    {
        return edit_scenario(
            std::move(value),
            [host](scenario& s) -> result<std::optional<std::string>*>
            {
                result<host_entry*> entry = host_of(s, host);
                if (!entry)
                {
                    return std::unexpected{ std::move(entry.error()) };
                }
                return &(*entry)->route;
            });
    }

    result<std::string> run_document::set_host_visibility_group(const std::size_t host, std::string value)
    {
        return edit_scenario(
            std::move(value),
            [host](scenario& s) -> result<std::string*>
            {
                result<host_entry*> entry = host_of(s, host);
                if (!entry)
                {
                    return std::unexpected{ std::move(entry.error()) };
                }
                return &(*entry)->visibility_group;
            });
    }

    // --- World setup ---

    result<std::string> run_document::set_world_setup_name(std::string value)
    {
        return edit_world(std::move(value), [](world_setup& w) { return field_of(w.name); });
    }

    result<pinned_world> run_document::set_pinned_world(pinned_world value)
    {
        return edit_world(std::move(value), [](world_setup& w) { return field_of(w.world); });
    }

    result<std::variant<frame_window, time_window>>
        run_document::set_window(std::variant<frame_window, time_window> value)
    {
        return edit_world(std::move(value), [](world_setup& w) { return field_of(w.window); });
    }

    result<bool> run_document::set_recorded_actors(const bool value)
    {
        return edit_world(value, [](world_setup& w) { return field_of(w.actors.recorded); });
    }

    result<stationary_actors> run_document::set_stationary_actors(const stationary_actors value)
    {
        return edit_world(value, [](world_setup& w) { return field_of(w.actors.stationary); });
    }

    result<void> run_document::add_actor(const std::size_t index, added_actor value)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        if (auto added = insert_at((*w)->actors.added, index, std::move(value), "actor"); !added)
        {
            return added;
        }
        touch(world_state_);
        return {};
    }

    result<added_actor> run_document::remove_actor(const std::size_t index)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        result<added_actor> removed = erase_at((*w)->actors.added, index, "actor");
        if (removed)
        {
            touch(world_state_);
        }
        return removed;
    }

    result<added_actor> run_document::set_actor(const std::size_t index, added_actor value)
    {
        return edit_world(
            std::move(value), [index](world_setup& w) { return element(w.actors.added, index, "actor"); });
    }

    result<void> run_document::add_route(const std::size_t index, route_definition value)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        if (auto added = insert_at((*w)->routes, index, std::move(value), "route"); !added)
        {
            return added;
        }
        touch(world_state_);
        return {};
    }

    result<route_definition> run_document::remove_route(const std::size_t index)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        result<route_definition> removed = erase_at((*w)->routes, index, "route");
        if (removed)
        {
            touch(world_state_);
        }
        return removed;
    }

    result<route_definition> run_document::set_route(const std::size_t index, route_definition value)
    {
        return edit_world(std::move(value), [index](world_setup& w) { return element(w.routes, index, "route"); });
    }

    result<void> run_document::add_spawn(const std::size_t index, spawn_point value)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        if (auto added = insert_at((*w)->spawns, index, std::move(value), "spawn"); !added)
        {
            return added;
        }
        touch(world_state_);
        return {};
    }

    result<spawn_point> run_document::remove_spawn(const std::size_t index)
    {
        result<world_setup*> w = world_value();
        if (!w)
        {
            return std::unexpected{ std::move(w.error()) };
        }
        result<spawn_point> removed = erase_at((*w)->spawns, index, "spawn");
        if (removed)
        {
            touch(world_state_);
        }
        return removed;
    }

    result<std::string> run_document::set_spawn_name(const std::size_t index, std::string value)
    {
        return edit_world(
            std::move(value),
            [index](world_setup& w) -> result<std::string*>
            {
                result<spawn_point*> spawn = element(w.spawns, index, "spawn");
                if (!spawn)
                {
                    return std::unexpected{ std::move(spawn.error()) };
                }
                return &(*spawn)->name;
            });
    }

    result<std::variant<route_spawn, pose_spawn>>
        run_document::set_spawn_placement(const std::size_t index, std::variant<route_spawn, pose_spawn> value)
    {
        return edit_world(
            std::move(value),
            [index](world_setup& w) -> result<std::variant<route_spawn, pose_spawn>*>
            {
                result<spawn_point*> spawn = element(w.spawns, index, "spawn");
                if (!spawn)
                {
                    return std::unexpected{ std::move(spawn.error()) };
                }
                return &(*spawn)->placement;
            });
    }

    result<std::variant<route_spawn, pose_spawn>>
        run_document::set_spawn_pose(const std::size_t index, const setup_pose value)
    {
        return set_spawn_placement(index, pose_spawn{ value });
    }

    result<std::variant<automatic, cell_xyz>> run_document::set_run_anchor(std::variant<automatic, cell_xyz> value)
    {
        return edit_world(std::move(value), [](world_setup& w) { return field_of(w.run_anchor); });
    }

    result<std::variant<automatic, double>> run_document::set_active_radius(std::variant<automatic, double> value)
    {
        return edit_world(std::move(value), [](world_setup& w) { return field_of(w.active_radius); });
    }

    // --- Host setups ---

    result<std::string> run_document::set_host_setup_name(const std::size_t host, std::string value)
    {
        return edit_host_setup(host, std::move(value), [](host_setup& h) { return field_of(h.name); });
    }

    result<document_vehicle> run_document::set_vehicle(const std::size_t host, document_vehicle value)
    {
        result<std::vector<std::size_t>> hosts = host_files(host);
        if (!hosts)
        {
            return std::unexpected{ std::move(hosts.error()) };
        }
        loaded_host& files = run_.hosts[host];
        for (const std::size_t i : *hosts | std::views::drop(1))
        {
            run_.hosts[i].setup.parsed.value->vehicle = value.files;
            run_.hosts[i].contact_mesh = value.contact_mesh;
            run_.hosts[i].display_model = value.display_model;
        }
        document_vehicle previous{
            .files = std::exchange(files.setup.parsed.value->vehicle, std::move(value.files)),
            .contact_mesh = std::exchange(files.contact_mesh, std::move(value.contact_mesh)),
            .display_model = std::exchange(files.display_model, std::move(value.display_model)),
        };
        for (const std::size_t i : *hosts)
        {
            host_states_[i].dirty = true;
            ++host_states_[i].revision;
        }
        ++revision_;
        return previous;
    }

    result<void> run_document::add_sensor(const std::size_t host, const std::size_t index, sensor_entry value)
    {
        result<std::vector<std::size_t>> hosts = host_files(host);
        if (!hosts)
        {
            return std::unexpected{ std::move(hosts.error()) };
        }
        if (index > run_.hosts[host].setup.parsed.value->sensors.size())
        {
            return std::unexpected{ refused(
                std::format(
                    "can't add a sensor at {} (of {})", index, run_.hosts[host].setup.parsed.value->sensors.size())) };
        }
        for (const std::size_t i : *hosts)
        {
            auto& sensors = run_.hosts[i].setup.parsed.value->sensors;
            sensors.insert(sensors.begin() + static_cast<std::ptrdiff_t>(std::min(index, sensors.size())), value);
            host_states_[i].dirty = true;
            ++host_states_[i].revision;
        }
        ++revision_;
        return {};
    }

    result<sensor_entry> run_document::remove_sensor(const std::size_t host, const std::size_t index)
    {
        result<std::vector<std::size_t>> hosts = host_files(host);
        if (!hosts)
        {
            return std::unexpected{ std::move(hosts.error()) };
        }
        result<sensor_entry> removed = erase_at(run_.hosts[host].setup.parsed.value->sensors, index, "sensor");
        if (!removed)
        {
            return removed;
        }
        for (const std::size_t i : *hosts)
        {
            if (i != host)
            {
                (void)erase_at(run_.hosts[i].setup.parsed.value->sensors, index, "sensor");
            }
            host_states_[i].dirty = true;
            ++host_states_[i].revision;
        }
        ++revision_;
        return removed;
    }

    result<sensor_entry> run_document::set_sensor(const std::size_t host, const std::size_t index, sensor_entry value)
    {
        return edit_host_setup(host, std::move(value), [index](host_setup& h) { return sensor_of(h, index); });
    }

#define AVIS_SENSOR_FIELD(setter, type, member)                                                    \
    result<type> run_document::setter(const std::size_t host, const std::size_t index, type value) \
    {                                                                                              \
        return edit_host_setup(                                                                    \
            host,                                                                                  \
            std::move(value),                                                                      \
            [index](host_setup& h) -> result<type*>                                                \
            {                                                                                      \
                result<sensor_entry*> sensor = sensor_of(h, index);                                \
                if (!sensor)                                                                       \
                {                                                                                  \
                    return std::unexpected{ std::move(sensor.error()) };                           \
                }                                                                                  \
                return &(*sensor)->member;                                                         \
            });                                                                                    \
    }

    AVIS_SENSOR_FIELD(set_sensor_name, std::string, name)
    AVIS_SENSOR_FIELD(set_sensor_kind, sensor_kind, kind)
    AVIS_SENSOR_FIELD(set_sensor_model, std::string, model)
    AVIS_SENSOR_FIELD(set_sensor_binding, pose_binding, binding)
    AVIS_SENSOR_FIELD(set_sensor_mount, mount_pose, mount)
    AVIS_SENSOR_FIELD(set_sensor_rate, std::optional<double>, rate_hz)
    AVIS_SENSOR_FIELD(set_sensor_phase, simulation_duration, phase)
    AVIS_SENSOR_FIELD(set_sensor_camera, std::optional<camera_kind_settings>, camera)
    AVIS_SENSOR_FIELD(set_sensor_lidar, std::optional<lidar_kind_settings>, lidar)
    AVIS_SENSOR_FIELD(set_sensor_parameters, std::string, parameters)

#undef AVIS_SENSOR_FIELD

    result<std::string> run_document::set_model_name(const std::size_t host, std::string value)
    {
        return edit_host_setup(host, std::move(value), [](host_setup& h) { return field_of(h.model.name); });
    }

    result<std::string> run_document::set_model_parameters(const std::size_t host, std::string value)
    {
        return edit_host_setup(host, std::move(value), [](host_setup& h) { return field_of(h.model.parameters); });
    }

    result<bool> run_document::set_ideal_objects_allowed(const std::size_t host, const bool value)
    {
        return edit_host_setup(host, value, [](host_setup& h) { return field_of(h.privileged.ideal_objects); });
    }

    result<bool> run_document::set_world_geometry_allowed(const std::size_t host, const bool value)
    {
        return edit_host_setup(host, value, [](host_setup& h) { return field_of(h.privileged.world_geometry); });
    }

    result<std::uint32_t> run_document::set_actuation_delay(const std::size_t host, const std::uint32_t value)
    {
        return edit_host_setup(host, value, [](host_setup& h) { return field_of(h.actuation_delay); });
    }

    // --- Visualization ---

    result<lidar_color_mode> run_document::set_lidar_color_mode(const lidar_color_mode value)
    {
        return edit_scenario(value, [](scenario& s) { return field_of(s.visualization.lidar.color_mode); }, true);
    }

    result<double> run_document::set_lidar_point_size(const double value)
    {
        return edit_scenario(value, [](scenario& s) { return field_of(s.visualization.lidar.point_size); }, true);
    }

    result<std::variant<world_sun, sun_override>> run_document::set_sun(std::variant<world_sun, sun_override> value)
    {
        return edit_scenario(
            std::move(value), [](scenario& s) { return field_of(s.visualization.environment.sun); }, true);
    }

    result<std::string> run_document::set_sky(std::string value)
    {
        return edit_scenario(
            std::move(value), [](scenario& s) { return field_of(s.visualization.environment.sky); }, true);
    }

    result<camera_mode> run_document::set_camera_mode(const camera_mode value)
    {
        return edit_scenario(value, [](scenario& s) { return field_of(s.visualization.camera.mode); }, true);
    }

    result<follow_camera> run_document::set_follow_camera(follow_camera value)
    {
        return edit_scenario(
            std::move(value), [](scenario& s) { return field_of(s.visualization.camera.follow); }, true);
    }

    result<std::optional<std::vector<std::string>>>
        run_document::set_layers(const std::string& host_id, std::optional<std::vector<std::string>> value)
    {
        result<scenario*> s = scenario_value(true);
        if (!s)
        {
            return std::unexpected{ std::move(s.error()) };
        }
        auto& layers = (*s)->visualization.layers;
        std::optional<std::vector<std::string>> previous;
        if (const auto found = layers.find(host_id); found != layers.end())
        {
            previous = std::move(found->second);
            layers.erase(found);
        }
        if (value)
        {
            layers.emplace(host_id, std::move(*value));
        }
        touch(scenario_state_);
        return previous;
    }

    result<std::vector<plot_settings>> run_document::set_plots(std::vector<plot_settings> value)
    {
        return edit_scenario(std::move(value), [](scenario& s) { return field_of(s.visualization.plots); }, true);
    }

    result<std::optional<std::vector<std::string>>>
        run_document::set_pause_on(std::optional<std::vector<std::string>> value)
    {
        return edit_scenario(std::move(value), [](scenario& s) { return field_of(s.visualization.pause_on); }, true);
    }
} // namespace avis::simulation
