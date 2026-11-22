// Saving and exporting a run (docs/tasks/15-scenario.md §15.6)

#include "avis/io/file_operations.h"
#include "avis/runtime.h"
#include "avis/simulation/run_file_hash.h"
#include "avis/simulation/run_files_save.h"
#include "avis/simulation/run_files_yaml.h"

#include <stdexec/execution.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>

namespace avis::simulation
{
    namespace
    {
        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return std::string{ text.begin(), text.end() };
        }

        std::filesystem::path from_utf8(const std::string_view text)
        {
            return std::filesystem::path{ std::u8string{ text.begin(), text.end() } };
        }

        std::vector<std::byte> to_bytes(const std::string_view text)
        {
            const auto* first = reinterpret_cast<const std::byte*>(text.data());
            return { first, first + text.size() };
        }

        avis::error refused(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }

        std::string role_of(const loaded_host& host)
        {
            return host.id.empty() ? std::string{ "host" } : host.id;
        }

        load_result<scenario> reparse(const loaded_file<scenario>& file, const std::string_view text)
        {
            return parse_scenario(text, utf8(file.path));
        }

        load_result<world_setup> reparse(const loaded_file<world_setup>& file, const std::string_view text)
        {
            return parse_world_setup(text, utf8(file.path), "world");
        }

        load_result<host_setup>
            reparse(const loaded_file<host_setup>& file, const std::string_view text, const std::string_view role)
        {
            return parse_host_setup(text, utf8(file.path), role);
        }

        // Whether the file's value isn't what its text as read parses to (or it was never read)
        template<typename T>
        bool is_changed(const loaded_file<T>& file, const std::optional<T>& value)
        {
            if (!file.read)
            {
                return true;
            }
            if constexpr (std::is_same_v<T, scenario>)
            {
                return parse_scenario(file.text, "").value != value;
            }
            else if constexpr (std::is_same_v<T, world_setup>)
            {
                return parse_world_setup(file.text, "").value != value;
            }
            else
            {
                return parse_host_setup(file.text, "").value != value;
            }
        }

        // Gives the file its new text and parse, and swaps its diagnostics in the run's list
        template<typename T>
        void replace_text(
            std::vector<diagnostic>& run_diagnostics, loaded_file<T>& file, std::string text, load_result<T> parsed)
        {
            std::erase_if(
                run_diagnostics,
                [&](const diagnostic& d)
                { return std::ranges::find(file.parsed.diagnostics, d) != file.parsed.diagnostics.end(); });
            run_diagnostics.insert(run_diagnostics.end(), parsed.diagnostics.begin(), parsed.diagnostics.end());
            file.text = std::move(text);
            file.read = true;
            file.parsed = std::move(parsed);
        }

        // --- Export names ---

        std::string lowercase(std::string text)
        {
            std::ranges::transform(
                text, text.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        // One name per source file in the export folder: the file's own, made unique with -2, -3, …
        class export_names
        {
        public:
            std::string name_of(const std::filesystem::path& source)
            {
                const std::filesystem::path key = source.lexically_normal();
                if (const auto found = names_.find(key); found != names_.end())
                {
                    return found->second;
                }
                const std::string stem = utf8(source.stem());
                const std::string extension = utf8(source.extension());
                std::string name = utf8(source.filename());
                for (int n = 2; taken_.contains(lowercase(name)); ++n)
                {
                    name = std::format("{}-{}{}", stem, n, extension);
                }
                taken_.insert(lowercase(name));
                names_.emplace(key, name);
                return name;
            }

        private:
            std::map<std::filesystem::path, std::string> names_;
            std::set<std::string> taken_; // lowercase: Windows names don't differ by case
        };
    } // namespace

    // --- Plans ---

    result<run_write_plan> plan_save(const run_files& run)
    {
        if (!run.scenario_file.parsed.value)
        {
            return std::unexpected{ refused("the scenario has errors; fix them before saving") };
        }

        run_write_plan plan;
        plan.result = run;
        run_files& out = plan.result;
        scenario& s = *out.scenario_file.parsed.value;

        const auto add_write = [&](const std::filesystem::path& path, const std::string& text) -> result<void>
        {
            if (path.empty())
            {
                return std::unexpected{ refused("a file to save has no path") };
            }
            plan.writes.push_back(planned_write{ path, to_bytes(text) });
            return {};
        };

        if (out.world_file && out.world_file->parsed.value && is_changed(*out.world_file, out.world_file->parsed.value))
        {
            loaded_file<world_setup>& world = *out.world_file;
            std::string text = format_world_setup(*world.parsed.value);
            if (auto added = add_write(world.path, text); !added)
            {
                return std::unexpected{ std::move(added.error()) };
            }
            s.world.hash = content_hash(text);
            load_result<world_setup> parsed = reparse(world, text);
            replace_text(out.diagnostics, world, std::move(text), std::move(parsed));
        }

        // The host setups to write, by path, with their text; a setup shared by several hosts is written once
        std::map<std::filesystem::path, std::string> written;
        const std::size_t count = std::min(out.hosts.size(), s.hosts.size());
        for (std::size_t i = 0; i < count; ++i)
        {
            const loaded_host& host = out.hosts[i];
            if (!host.setup.parsed.value || !is_changed(host.setup, host.setup.parsed.value))
            {
                continue;
            }
            std::string text = format_host_setup(*host.setup.parsed.value);
            const auto [found, inserted] = written.try_emplace(host.setup.path, text);
            if (!inserted && found->second != text)
            {
                return std::unexpected{ refused(
                    std::format(
                        "hosts[{}] shares '{}' with another host but has a different host setup",
                        i,
                        utf8(host.setup.path))) };
            }
            if (inserted)
            {
                if (auto added = add_write(host.setup.path, text); !added)
                {
                    return std::unexpected{ std::move(added.error()) };
                }
            }
        }
        // Every host whose setup is written gets the new text and pin, the unchanged ones that share it too
        for (std::size_t i = 0; i < count; ++i)
        {
            loaded_host& host = out.hosts[i];
            if (const auto found = written.find(host.setup.path); found != written.end())
            {
                s.hosts[i].setup.hash = content_hash(found->second);
                load_result<host_setup> parsed = reparse(host.setup, found->second, role_of(host));
                replace_text(out.diagnostics, host.setup, found->second, std::move(parsed));
            }
        }

        loaded_file<scenario>& scenario_file = out.scenario_file;
        if (is_changed(scenario_file, scenario_file.parsed.value))
        {
            std::string text = format_scenario(*scenario_file.parsed.value);
            if (auto added = add_write(scenario_file.path, text); !added)
            {
                return std::unexpected{ std::move(added.error()) };
            }
            load_result<scenario> parsed = reparse(scenario_file, text);
            replace_text(out.diagnostics, scenario_file, std::move(text), std::move(parsed));
        }
        return plan;
    }

    result<run_write_plan> plan_export(const run_files& run, const std::filesystem::path& directory)
    {
        const auto& scenario_value = run.scenario_file.parsed.value;
        if (!scenario_value)
        {
            return std::unexpected{ refused("the scenario has errors; fix them before exporting") };
        }
        if (!run.world_file || !run.world_file->read || !run.world_file->parsed.value)
        {
            return std::unexpected{ refused(
                "the world setup has errors or couldn't be read; fix it before exporting") };
        }
        const std::size_t count = scenario_value->hosts.size();
        if (run.hosts.size() < count)
        {
            return std::unexpected{ refused("the run has fewer host setups than the scenario has hosts") };
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            const loaded_host& host = run.hosts[i];
            if (!host.setup.read || !host.setup.parsed.value)
            {
                return std::unexpected{ refused(
                    std::format(
                        "the host setup of hosts[{}] has errors or couldn't be read; fix it before exporting", i)) };
            }
            const bool display_unread = host.display_model && !host.display_model->read;
            if (!host.contact_mesh.read || display_unread)
            {
                return std::unexpected{ refused(std::format("a mesh of hosts[{}] couldn't be read", i)) };
            }
        }

        run_write_plan plan;
        plan.directories.push_back(directory);
        plan.result = run;
        run_files& out = plan.result;
        scenario& s = *out.scenario_file.parsed.value;
        out.diagnostics.clear();

        export_names names;
        const std::string scenario_name = names.name_of(run.scenario_file.path);
        const auto target = [&](const std::string& name) { return directory / from_utf8(name); };

        // A file is copied as it is when its value with the new references is what its text parses to
        const auto text_of = [](const auto& file, const auto& value, const auto& format)
        {
            using value_type = std::remove_cvref_t<decltype(value)>;
            return is_changed(file, std::optional<value_type>{ value }) ? std::optional{ format(value) } : std::nullopt;
        };

        // The meshes, then the world setup and the host setups, then the scenario
        std::set<std::filesystem::path> meshes_written;
        std::map<std::filesystem::path, std::string> setups_written; // host setup source -> its export name
        std::vector<planned_write> setup_writes;
        for (std::size_t i = 0; i < count; ++i)
        {
            loaded_host& host = out.hosts[i];
            host_setup& setup = *host.setup.parsed.value;
            const std::filesystem::path source = host.setup.path;

            const auto export_mesh = [&](loaded_mesh& mesh, file_reference& reference)
            {
                const std::string name = names.name_of(mesh.path);
                reference.path = name;
                if (meshes_written.insert(mesh.path.lexically_normal()).second)
                {
                    plan.writes.push_back(planned_write{ target(name), mesh.bytes });
                }
                mesh.path = target(name);
            };
            export_mesh(host.contact_mesh, setup.vehicle.contact_mesh);
            if (host.display_model && setup.vehicle.display_model)
            {
                export_mesh(*host.display_model, *setup.vehicle.display_model);
            }

            const std::string name = names.name_of(source);
            s.hosts[i].setup.path = name;
            const std::optional<std::string> formatted = text_of(host.setup, setup, &format_host_setup);
            std::string text = formatted ? *formatted : host.setup.text;
            if (formatted)
            {
                s.hosts[i].setup.hash = content_hash(text);
            }
            if (setups_written.try_emplace(source.lexically_normal(), name).second)
            {
                setup_writes.push_back(planned_write{ target(name), to_bytes(text) });
            }
            host.setup.path = target(name);
            host.setup.text = std::move(text);
            host.setup.parsed = reparse(host.setup, host.setup.text, role_of(host));
        }

        loaded_file<world_setup>& world = *out.world_file;
        const std::string world_name = names.name_of(world.path);
        s.world.path = world_name;
        if (const std::optional<std::string> formatted = text_of(world, *world.parsed.value, &format_world_setup))
        {
            world.text = *formatted;
            s.world.hash = content_hash(world.text);
        }
        world.path = target(world_name);
        world.parsed = reparse(world, world.text);
        plan.writes.push_back(planned_write{ world.path, to_bytes(world.text) });
        plan.writes.insert(plan.writes.end(), setup_writes.begin(), setup_writes.end());

        loaded_file<scenario>& scenario_file = out.scenario_file;
        scenario_file.text = format_scenario(s);
        scenario_file.path = target(scenario_name);
        scenario_file.read = true;
        scenario_file.parsed = reparse(scenario_file, scenario_file.text);
        plan.writes.push_back(planned_write{ scenario_file.path, to_bytes(scenario_file.text) });

        // The exported run's diagnostics are its files' own
        const auto append = [&](const std::vector<diagnostic>& d)
        { out.diagnostics.insert(out.diagnostics.end(), d.begin(), d.end()); };
        append(scenario_file.parsed.diagnostics);
        append(world.parsed.diagnostics);
        for (std::size_t i = 0; i < count; ++i)
        {
            append(out.hosts[i].setup.parsed.diagnostics);
        }
        return plan;
    }

    std::filesystem::path autosave_path(const std::filesystem::path& path)
    {
        std::filesystem::path autosave = path;
        autosave += ".autosave";
        return autosave;
    }

    // --- The sender ---

    namespace detail
    {
        struct run_write_receiver
        {
            using receiver_concept = stdexec::receiver_tag;

            void set_value() noexcept;
            void set_error(avis::error error) noexcept;
            void set_stopped() noexcept;

            auto get_env() const noexcept
            {
                return stdexec::prop{ stdexec::get_stop_token, token };
            }

            run_write_core* core;
            stdexec::inplace_stop_token token;
        };

        using run_write_file_operation =
            decltype(stdexec::connect(std::declval<io::write_file_sender>(), std::declval<run_write_receiver>()));

        struct run_write_core
        {
            run_write_core(run_write_operation& owner, io::io_context& context, result<run_write_plan> plan) :
                owner{ &owner },
                context{ &context },
                plan{ std::move(plan) }
            {}

            void begin() noexcept
            {
                if (!plan)
                {
                    owner->complete(std::unexpected{ std::move(plan.error()) });
                    return;
                }
                for (const std::filesystem::path& directory : plan->directories)
                {
                    std::error_code code;
                    std::filesystem::create_directories(directory, code);
                    if (code)
                    {
                        owner->complete(
                            std::unexpected{ make_error(
                                generic_error_kind::invalid_configuration,
                                std::format("'{}' can't be created: {}", utf8(directory), code.message())) });
                        return;
                    }
                }
                operations.resize(plan->writes.size());
                start_write(0);
            }

            void request_stop() noexcept
            {
                stop_requested.store(true, std::memory_order_relaxed);
                stop_source.request_stop();
            }

            // Starts write index, or completes after the last one. Two references, the start and the completion, so
            // a write completing inline in start() is handled once start() returned.
            void start_write(const std::size_t index) noexcept
            {
                if (index == plan->writes.size())
                {
                    owner->complete(std::move(plan->result));
                    return;
                }
                if (stop_requested.load(std::memory_order_relaxed))
                {
                    owner->complete_stopped();
                    return;
                }
                try
                {
                    const planned_write& write = plan->writes[index];
                    operations[index] =
                        std::unique_ptr<run_write_file_operation>{ new run_write_file_operation{ stdexec::connect(
                            io::write_file(*context, write.path, write.bytes, io::write_policy::atomic_replace),
                            run_write_receiver{ .core = this, .token = stop_source.get_token() }) } };
                }
                catch (...)
                {
                    owner->complete(std::unexpected(avis::make_error(std::current_exception())));
                    return;
                }
                current = index;
                outcome.reset();
                pending.store(2, std::memory_order_relaxed);
                stdexec::start(*operations[index]);
                release();
            }

            void release() noexcept
            {
                if (pending.fetch_sub(1, std::memory_order_acq_rel) == 1)
                {
                    write_finished();
                }
            }

            void write_finished() noexcept
            {
                if (!outcome)
                {
                    owner->complete_stopped(); // the write stopped
                    return;
                }
                if (!*outcome)
                {
                    owner->complete(std::unexpected{ std::move(outcome->error()) });
                    return;
                }
                start_write(current + 1);
            }

            run_write_operation* owner;
            io::io_context* context;
            result<run_write_plan> plan;

            // One per write, kept until the operation is destroyed: the next write starts from inside the previous
            // one's completion
            std::vector<std::unique_ptr<run_write_file_operation>> operations;
            std::size_t current = 0;
            std::optional<result<void>> outcome; // the current write's; empty when it stopped
            std::atomic<int> pending{ 0 };

            stdexec::inplace_stop_source stop_source;
            std::atomic<bool> stop_requested{ false };
        };

        void run_write_receiver::set_value() noexcept
        {
            core->outcome.emplace();
            core->release();
        }

        void run_write_receiver::set_error(avis::error error) noexcept
        {
            core->outcome.emplace(std::unexpected{ std::move(error) });
            core->release();
        }

        void run_write_receiver::set_stopped() noexcept
        {
            core->release();
        }

        run_write_operation::run_write_operation(io::io_context& context, result<run_write_plan> plan) :
            core_{ std::make_unique<run_write_core>(*this, context, std::move(plan)) }
        {}

        run_write_operation::~run_write_operation() = default;

        void run_write_operation::begin() noexcept
        {
            core_->begin();
        }

        void run_write_operation::request_stop() noexcept
        {
            core_->request_stop();
        }

        run_write_sender make_run_write_sender(io::io_context& context, result<run_write_plan> plan)
        {
            return { context, std::move(plan) };
        }
    } // namespace detail

    run_write_sender write_run(io::io_context& context, run_write_plan plan)
    {
        return detail::make_run_write_sender(context, std::move(plan));
    }

    run_write_sender save_run(const run_files& run)
    {
        return save_run(avis::runtime::io_context(), run);
    }

    run_write_sender save_run(io::io_context& context, const run_files& run)
    {
        return detail::make_run_write_sender(context, plan_save(run));
    }

    run_write_sender export_run(const run_files& run, const std::filesystem::path& directory)
    {
        return export_run(avis::runtime::io_context(), run, directory);
    }

    run_write_sender export_run(io::io_context& context, const run_files& run, const std::filesystem::path& directory)
    {
        return detail::make_run_write_sender(context, plan_export(run, directory));
    }
} // namespace avis::simulation
