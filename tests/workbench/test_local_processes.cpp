// The local processes (docs/tasks/12-workbench.md §12.27): the World and the Driver Host the Workbench starts itself,
// here avis_local_process_fake (next to avis_tests.exe), which runs the fake World or host and declares its liveliness
// token. They're started, found and bound; a touched binary restarts its process before the next start; a killed one
// is reported.

#include "helpers/network_ports.h"
#include "helpers/network_sessions.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "simulation/connection_thread.h"
#include "simulation/local_processes.h"

#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <Windows.h>

using namespace avis::workbench::simulation;
using namespace std::chrono_literals;

namespace
{
    std::filesystem::path fake_executable()
    {
        std::wstring path(MAX_PATH, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        path.resize(length);
        return std::filesystem::path{ path }.parent_path() / "avis_local_process_fake.exe";
    }

    struct captured_line
    {
        std::string source;
        bool error = false;
        std::string text;
    };

    class local_fixture : public avis::tests::runtime_fixture
    {
    protected:
        local_fixture()
        {
            // The fakes connect to the Workbench's endpoint, which their configuration file names
            std::ofstream{ folder_.path() / "local.cfg" } << endpoint_ << "\n";
        }

        local_processes_settings settings() const
        {
            const local_process_paths paths{ .executable = fake_executable(),
                                             .configuration = folder_.path() / "local.cfg" };
            return { .world = paths, .driver_host = paths };
        }

        local_processes::callbacks callbacks()
        {
            return { .line =
                         [this](const std::string& source, const bool error, std::string line)
                     {
                         const std::scoped_lock lock{ mutex_ };
                         lines_.push_back({ source, error, std::move(line) });
                     },
                     .exited =
                         [this](const local_role role, const std::string& source, const std::uint32_t code)
                     {
                         const std::scoped_lock lock{ mutex_ };
                         exits_.push_back({ role, source, code });
                     } };
        }

        bool has_line(const std::string& source, const bool error, const std::string& part)
        {
            const std::scoped_lock lock{ mutex_ };
            return std::ranges::any_of(
                lines_,
                [&](const captured_line& line)
                { return line.source == source && line.error == error && line.text.contains(part); });
        }

        std::size_t exit_count()
        {
            const std::scoped_lock lock{ mutex_ };
            return exits_.size();
        }

        std::unique_ptr<connection_thread> connections()
        {
            connection_settings made{ .workbench_version = "test" };
            made.network = avis::tests::loopback_configuration({ endpoint_ });
            auto started = connection_thread::start(avis::runtime::thread_pool(), std::move(made), {});
            REQUIRE(started);
            return std::move(*started);
        }

        // Binds what's local and waits for the answer
        static bool bind(connection_thread& connections, std::string world, std::string host)
        {
            std::atomic<int> answer{ -1 };
            connections.bind_local(
                std::move(world), host, host, 20s, [&](const bool bound) { answer = bound ? 1 : 0; });
            REQUIRE(avis::tests::wait_for([&] { return answer.load() >= 0; }, 30s));
            return answer.load() == 1;
        }

        struct exit_record
        {
            local_role role;
            std::string source;
            std::uint32_t code;
        };

        avis::tests::temporary_directory folder_;
        std::string endpoint_ = avis::tests::free_loopback_endpoint();
        std::mutex mutex_;
        std::vector<captured_line> lines_;
        std::vector<exit_record> exits_;
    };

    const local_status* status_of(const std::vector<local_status>& statuses, const local_role role)
    {
        const auto found = std::ranges::find(statuses, role, &local_status::role);
        return found == statuses.end() ? nullptr : &*found;
    }
} // namespace

TEST_CASE_METHOD(
    local_fixture,
    "local processes: they're started, found and bound, with their output tagged",
    "[workbench][network]")
{
    REQUIRE(std::filesystem::exists(fake_executable()));
    auto connections = this->connections();
    connections->set_scenario_hosts({ "host-a" });

    local_processes local{ settings(), callbacks() };
    auto started = local.ensure("host-a");
    REQUIRE(started);
    REQUIRE(started->size() == 2);
    CHECK((*started)[0].role == local_role::world);
    CHECK((*started)[0].id == local_world_id);
    CHECK((*started)[0].reason == "not running");
    CHECK_FALSE((*started)[0].restarted);
    CHECK((*started)[1].id == "host-a");

    // Each line tagged by its source, stdout and stderr apart
    CHECK(avis::tests::wait_for([&] { return has_line("world", false, "fake world local-world is up"); }, 20s));
    CHECK(avis::tests::wait_for([&] { return has_line("host-a", false, "fake host host-a is up"); }, 20s));
    CHECK(avis::tests::wait_for([&] { return has_line("world", true, "a line on stderr"); }, 20s));

    CHECK(bind(*connections, std::string{ local_world_id }, "host-a"));
    const connection_state state = connections->state();
    REQUIRE(state.world);
    CHECK(state.world->description.world_id == local_world_id);
    REQUIRE(state.hosts.size() == 1);
    CHECK(state.hosts[0].slot == "host-a");
    CHECK(state.hosts[0].description.build_id == "fake-build");

    // Nothing to do the second time
    auto again = local.ensure("host-a");
    REQUIRE(again);
    CHECK(again->empty());
    const std::vector<local_status> statuses = local.statuses();
    REQUIRE(statuses.size() == 2);
    CHECK(statuses[0].running);
    CHECK(statuses[0].process_id != 0);

    // Stopped with the session: no exit is reported for a process that was asked to end
    connections.reset();
    local.stop();
    CHECK(local.statuses().empty());
    CHECK(exit_count() == 0);
}

TEST_CASE_METHOD(
    local_fixture,
    "local processes: a touched binary or another host id restarts its process before the next start",
    "[workbench][network]")
{
    auto connections = this->connections();
    connections->set_scenario_hosts({ "host-a" });
    local_processes local{ settings(), callbacks() };
    REQUIRE(local.ensure("host-a"));
    REQUIRE(bind(*connections, std::string{ local_world_id }, "host-a"));
    const std::string first_world_zenoh_id = connections->state().world->zenoh_id;
    const std::uint32_t first_world = status_of(local.statuses(), local_role::world)->process_id;

    // A rebuild: the executable's last-write time changes. Both run from it, so both restart.
    const std::filesystem::path executable = fake_executable();
    std::filesystem::last_write_time(executable, std::filesystem::file_time_type::clock::now());
    auto restarted = local.ensure("host-a");
    REQUIRE(restarted);
    REQUIRE(restarted->size() == 2);
    CHECK((*restarted)[0].restarted);
    CHECK((*restarted)[0].reason == "executable changed");
    CHECK(status_of(local.statuses(), local_role::world)->process_id != first_world);

    // Rebound: the World under the same id is another process now
    REQUIRE(bind(*connections, std::string{ local_world_id }, "host-a"));
    CHECK(connections->state().world->zenoh_id != first_world_zenoh_id);

    // Another scenario's first host: only the Driver Host restarts
    auto other = local.ensure("host-b");
    REQUIRE(other);
    REQUIRE(other->size() == 1);
    CHECK((*other)[0].role == local_role::driver_host);
    CHECK((*other)[0].id == "host-b");
    CHECK((*other)[0].reason == "host id changed");
    CHECK(exit_count() == 0); // asked to end, not lost
}

TEST_CASE_METHOD(
    local_fixture, "local processes: one that's killed is reported lost, and started again", "[workbench][network]")
{
    local_processes local{ settings(), callbacks() };
    REQUIRE(local.ensure(std::nullopt)); // no host id: the World only
    std::vector<local_status> statuses = local.statuses();
    REQUIRE(statuses.size() == 1);
    REQUIRE(statuses[0].running);

    const HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, statuses[0].process_id);
    REQUIRE(process != nullptr);
    TerminateProcess(process, 7);
    WaitForSingleObject(process, 5000);
    CloseHandle(process);

    REQUIRE(avis::tests::wait_for([&] { return exit_count() == 1; }, 10s));
    {
        const std::scoped_lock lock{ mutex_ };
        CHECK(exits_[0].role == local_role::world);
        CHECK(exits_[0].source == "world");
        CHECK(exits_[0].code == 7);
    }
    statuses = local.statuses();
    REQUIRE(statuses.size() == 1);
    CHECK_FALSE(statuses[0].running);
    CHECK(statuses[0].exit_code == 7u);

    auto again = local.ensure(std::nullopt);
    REQUIRE(again);
    REQUIRE(again->size() == 1);
    CHECK((*again)[0].restarted);
    CHECK((*again)[0].reason == "exited with code 7");
    CHECK(local.statuses()[0].running);
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "local processes: an executable that isn't there fails to start", "[workbench][unit]")
{
    local_processes local{ { .world = { .executable = "C:/nowhere/avis_world.exe" } }, {} };
    auto started = local.ensure("host-a"); // no Driver Host executable: left alone
    REQUIRE_FALSE(started);
    CHECK(started.error().message.contains("can't be read"));
    CHECK(local.statuses().empty());
}
