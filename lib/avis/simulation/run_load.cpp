// load_run (docs/tasks/15-scenario.md §15.3): the scenario, then the world setup and the host setups, then the meshes

#include "avis/io/file_operations.h"
#include "avis/runtime.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <exception>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace avis::simulation
{
    namespace detail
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

            // A path written in a run file, relative to the directory of the file that contains it (04 §2.1)
            std::filesystem::path resolve(const std::filesystem::path& containing_file, const std::string_view written)
            {
                return (containing_file.parent_path() / from_utf8(written)).lexically_normal();
            }

            std::string to_text(const std::vector<std::byte>& bytes)
            {
                return std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
            }

            void append(std::vector<diagnostic>& target, const std::vector<diagnostic>& source)
            {
                target.insert(target.end(), source.begin(), source.end());
            }

            // A referenced file that couldn't be read, at the reference's path
            diagnostic unreadable(
                const std::string& path,
                const path_locations& locations,
                const std::filesystem::path& file,
                const avis::error& error)
            {
                return diagnostic{
                    .severity = diagnostic_severity::error,
                    .path = path,
                    .message = std::format("'{}' can't be read: {}", utf8(file), error.message),
                    .location = locate(locations, path),
                };
            }

            constexpr std::size_t round_count = 3; // the scenario; the setups; the meshes
        } // namespace

        // Receives one read
        struct run_load_read_receiver
        {
            using receiver_concept = stdexec::receiver_tag;

            void set_value(std::vector<std::byte> bytes) noexcept;
            void set_error(avis::error error) noexcept;
            void set_stopped() noexcept;

            auto get_env() const noexcept
            {
                return stdexec::prop{ stdexec::get_stop_token, token };
            }

            run_load_core* core;
            std::size_t round;
            std::size_t index;
            stdexec::inplace_stop_token token;
        };

        // Receives the hop to the parallel scheduler once a round's reads completed. No stop token: the hop always
        // runs, and the continuation decides how the load goes on.
        struct run_load_hop_receiver
        {
            using receiver_concept = stdexec::receiver_tag;

            void set_value() noexcept;
            template<class Error>
            void set_error(Error&& error) noexcept;
            void set_stopped() noexcept;

            stdexec::env<> get_env() const noexcept
            {
                return {};
            }

            run_load_core* core;
            std::size_t round;
        };

        using run_load_read_operation =
            decltype(stdexec::connect(std::declval<io::read_file_sender>(), std::declval<run_load_read_receiver>()));
        using run_load_hop_operation = decltype(stdexec::connect(
            stdexec::schedule(std::declval<stdexec::parallel_scheduler>()), std::declval<run_load_hop_receiver>()));

        struct run_load_read
        {
            std::filesystem::path path;
            std::optional<result<std::vector<std::byte>>> outcome; // empty when the read stopped
            std::unique_ptr<run_load_read_operation> operation;
        };

        // One round of reads. Its operations stay alive until the load is destroyed, since the next round starts from
        // inside this round's hop.
        struct run_load_round
        {
            std::vector<run_load_read> reads;
            std::unique_ptr<run_load_hop_operation> hop;
            std::atomic<std::size_t> pending{ 0 };
        };

        struct run_load_core
        {
            run_load_core(run_load_operation& owner, io::io_context& context, std::filesystem::path scenario_path) :
                owner{ &owner },
                context{ &context },
                scenario_path{ std::move(scenario_path) }
            {}

            void begin() noexcept
            {
                start_round(0, { scenario_path });
            }

            void request_stop() noexcept
            {
                stop_requested.store(true, std::memory_order_relaxed);
                stop_source.request_stop();
            }

            // Connects and starts a round's reads; the last one to complete (or this call, for none) hops to the
            // parallel scheduler
            void start_round(const std::size_t index, std::vector<std::filesystem::path> paths) noexcept
            {
                run_load_round& round = rounds[index];
                try
                {
                    round.reads.resize(paths.size());
                    for (std::size_t i = 0; i < paths.size(); ++i)
                    {
                        round.reads[i].path = std::move(paths[i]);
                        round.reads[i].operation =
                            std::unique_ptr<run_load_read_operation>{ new run_load_read_operation{ stdexec::connect(
                                io::read_file(*context, round.reads[i].path),
                                run_load_read_receiver{
                                    .core = this, .round = index, .index = i, .token = stop_source.get_token() }) } };
                    }
                    round.hop = std::unique_ptr<run_load_hop_operation>{ new run_load_hop_operation{ stdexec::connect(
                        stdexec::schedule(stdexec::get_parallel_scheduler()),
                        run_load_hop_receiver{ .core = this, .round = index }) } };
                }
                catch (...)
                {
                    owner->complete(std::unexpected(avis::make_error(std::current_exception())));
                    return;
                }

                // One reference per read plus this one, so a read completing inline can't end the round early
                round.pending.store(round.reads.size() + 1, std::memory_order_relaxed);
                for (const run_load_read& read : round.reads)
                {
                    stdexec::start(*read.operation);
                }
                release(index);
            }

            // Drops one reference; the last one hops to the parallel scheduler. Touches nothing after that.
            void release(const std::size_t index) noexcept
            {
                if (rounds[index].pending.fetch_sub(1, std::memory_order_acq_rel) == 1)
                {
                    stdexec::start(*rounds[index].hop);
                }
            }

            // On a parallel worker, after a round's reads completed
            void round_finished(const std::size_t index) noexcept
            {
                if (stop_requested.load(std::memory_order_relaxed) || read_stopped.load(std::memory_order_relaxed))
                {
                    owner->complete_stopped();
                    return;
                }
                try
                {
                    switch (index)
                    {
                    case 0:
                        scenario_read();
                        return;
                    case 1:
                        setups_read();
                        return;
                    default:
                        meshes_read();
                        return;
                    }
                }
                catch (...)
                {
                    owner->complete(std::unexpected(avis::make_error(std::current_exception())));
                }
            }

            void fail(avis::error error) noexcept
            {
                owner->complete(std::unexpected(std::move(error)));
            }

            // Round 0: parse the scenario and read what it references
            void scenario_read()
            {
                run_load_read& read = rounds[0].reads[0];
                if (!*read.outcome)
                {
                    fail(std::move(read.outcome->error())); // the scenario itself can't be read
                    return;
                }

                loaded_file<scenario>& file = files.scenario_file;
                file.path = read.path;
                file.read = true;
                file.text = to_text(**read.outcome);
                file.parsed = parse_scenario(file.text, utf8(file.path));
                append(files.diagnostics, file.parsed.diagnostics);
                if (!file.parsed.value)
                {
                    owner->complete(std::move(files));
                    return;
                }

                const scenario& s = *file.parsed.value;
                std::vector<std::filesystem::path> paths;
                paths.push_back(resolve(file.path, s.world.path));
                for (const host_entry& host : s.hosts)
                {
                    paths.push_back(resolve(file.path, host.setup.path));
                }
                start_round(1, std::move(paths));
            }

            // Round 1: parse the world setup and the host setups, and read the meshes
            void setups_read()
            {
                const loaded_file<scenario>& scenario_file = files.scenario_file;
                const scenario& s = *scenario_file.parsed.value;
                std::vector<run_load_read>& reads = rounds[1].reads;

                loaded_file<world_setup>& world = files.world_file.emplace();
                world.path = reads[0].path;
                if (*reads[0].outcome)
                {
                    world.read = true;
                    world.text = to_text(**reads[0].outcome);
                    world.parsed = parse_world_setup(world.text, utf8(world.path), "world");
                    append(files.diagnostics, world.parsed.diagnostics);
                }
                else
                {
                    files.diagnostics.push_back(unreadable(
                        "world.setup", scenario_file.parsed.locations, world.path, reads[0].outcome->error()));
                }

                std::vector<std::filesystem::path> meshes;
                for (std::size_t i = 0; i < s.hosts.size(); ++i)
                {
                    const run_load_read& read = reads[i + 1];
                    loaded_host& host = files.hosts.emplace_back();
                    host.id = s.hosts[i].id;
                    host.setup.path = read.path;
                    if (!*read.outcome)
                    {
                        files.diagnostics.push_back(unreadable(
                            std::format("hosts[{}].setup", i),
                            scenario_file.parsed.locations,
                            read.path,
                            read.outcome->error()));
                        continue;
                    }
                    host.setup.read = true;
                    host.setup.text = to_text(**read.outcome);
                    host.setup.parsed =
                        parse_host_setup(host.setup.text, utf8(host.setup.path), host.id.empty() ? "host" : host.id);
                    append(files.diagnostics, host.setup.parsed.diagnostics);
                    if (!host.setup.parsed.value)
                    {
                        continue;
                    }

                    const vehicle_files& vehicle = host.setup.parsed.value->vehicle;
                    host.contact_mesh.path = resolve(host.setup.path, vehicle.contact_mesh.path);
                    mesh_owners.push_back({ i, false });
                    meshes.push_back(host.contact_mesh.path);
                    if (vehicle.display_model)
                    {
                        host.display_model.emplace().path = resolve(host.setup.path, vehicle.display_model->path);
                        mesh_owners.push_back({ i, true });
                        meshes.push_back(host.display_model->path);
                    }
                }
                start_round(2, std::move(meshes));
            }

            // Round 2: the meshes' bytes
            void meshes_read()
            {
                std::vector<run_load_read>& reads = rounds[2].reads;
                for (std::size_t i = 0; i < reads.size(); ++i)
                {
                    loaded_host& host = files.hosts[mesh_owners[i].host];
                    loaded_mesh& mesh = mesh_owners[i].display_model ? *host.display_model : host.contact_mesh;
                    if (*reads[i].outcome)
                    {
                        mesh.read = true;
                        mesh.bytes = std::move(**reads[i].outcome);
                        continue;
                    }
                    const std::string role = host.id.empty() ? "host" : host.id;
                    const std::string path = std::format(
                        "{}.vehicle.{}.file", role, mesh_owners[i].display_model ? "display_model" : "contact_mesh");
                    files.diagnostics.push_back(
                        unreadable(path, host.setup.parsed.locations, mesh.path, reads[i].outcome->error()));
                }
                owner->complete(std::move(files));
            }

            struct mesh_owner
            {
                std::size_t host;
                bool display_model;
            };

            run_load_operation* owner;
            io::io_context* context;
            std::filesystem::path scenario_path;

            run_files files;
            std::vector<mesh_owner> mesh_owners; // round 2's reads, in order
            std::array<run_load_round, round_count> rounds;

            stdexec::inplace_stop_source stop_source; // stops the outstanding reads
            std::atomic<bool> stop_requested{ false }; // the receiver asked to stop
            std::atomic<bool> read_stopped{ false }; // a read completed with set_stopped (its context is stopping)
        };

        void run_load_read_receiver::set_value(std::vector<std::byte> bytes) noexcept
        {
            core->rounds[round].reads[index].outcome = std::move(bytes);
            core->release(round);
        }

        void run_load_read_receiver::set_error(avis::error error) noexcept
        {
            core->rounds[round].reads[index].outcome = std::unexpected(std::move(error));
            core->release(round);
        }

        void run_load_read_receiver::set_stopped() noexcept
        {
            core->read_stopped.store(true, std::memory_order_relaxed);
            core->release(round);
        }

        void run_load_hop_receiver::set_value() noexcept
        {
            core->round_finished(round);
        }

        template<class Error>
        void run_load_hop_receiver::set_error(Error&& error) noexcept
        {
            core->fail(threading::detail::to_internal_error(std::forward<Error>(error)));
        }

        void run_load_hop_receiver::set_stopped() noexcept
        {
            // The parallel scheduler is stopping: the load can't go on
            if (core->stop_requested.load(std::memory_order_relaxed))
            {
                core->owner->complete_stopped();
                return;
            }
            core->fail(make_error(generic_error_kind::cancelled, "load_run: the parallel scheduler is stopping"));
        }

        run_load_operation::run_load_operation(io::io_context& context, std::filesystem::path scenario_path) :
            core_{ std::make_unique<run_load_core>(*this, context, std::move(scenario_path)) }
        {}

        run_load_operation::~run_load_operation() = default;

        void run_load_operation::begin() noexcept
        {
            core_->begin();
        }

        void run_load_operation::request_stop() noexcept
        {
            core_->request_stop();
        }
    } // namespace detail

    run_load_sender load_run(std::filesystem::path scenario_path)
    {
        return load_run(avis::runtime::io_context(), std::move(scenario_path));
    }

    run_load_sender load_run(io::io_context& context, std::filesystem::path scenario_path)
    {
        return { context, std::move(scenario_path) };
    }
} // namespace avis::simulation
