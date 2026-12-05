#ifndef AVIS_WORKBENCH_SIMULATION_LOCAL_PROCESSES_H
#define AVIS_WORKBENCH_SIMULATION_LOCAL_PROCESSES_H

// The World and the Driver Host the Workbench starts itself (docs/design/12-workbench.md §13, D-241,
// docs/tasks/12-workbench.md §12.27), from workbench.yaml's `local_processes`.
//
// - The World runs with `--world-id local-world`, the Driver Host with `--host-id` set to the scenario's first host
//   id, each with `--configuration` when one is given. Binding them is the connection thread's (bind_local): once
//   their liveliness tokens are seen, like scouted ones.
// - Their stdout and stderr come out a line at a time, tagged by source ("world" or the host id).
// - ensure() is what every Start (and Start Local Processes) calls: it starts a process that isn't running, and
//   restarts one whose executable's last-write time or size changed since it started (a rebuild), or the Driver Host
//   when the scenario's first host id changed. The caller rebinds what it restarted.
// - A process that exits on its own is reported (`exited`); the next ensure() starts it again.
// - stop() (and the destructor) ends them: after the connection thread's disconnect, at exit. They run in a job object
//   that kills them with the Workbench, so a crash doesn't leave them behind. They aren't asked to end first: a GUI
//   process can't send a console Ctrl event to them, and they're unbound by then.
//
// Threads: ensure(), stop() and statuses() from one thread (the GUI's); the callbacks come from each process's reader
// threads.

#include "avis/error.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    // The World's id when it runs locally
    inline constexpr std::string_view local_world_id = "local-world";

    enum class local_role : std::uint8_t
    {
        world,
        driver_host
    };

    std::string_view to_string(local_role role) noexcept;

    struct local_process_paths
    {
        std::filesystem::path executable; // empty: not started
        std::filesystem::path configuration; // empty: no --configuration
    };

    struct local_processes_settings
    {
        local_process_paths world;
        local_process_paths driver_host;
    };

    // What changed in a process's executable since it started
    struct executable_stamp
    {
        std::filesystem::file_time_type last_write{};
        std::uintmax_t size = 0;

        friend bool operator==(const executable_stamp&, const executable_stamp&) = default;
    };

    // The stamp of `executable` now; nullopt when it can't be read
    std::optional<executable_stamp> stamp_of(const std::filesystem::path& executable);

    struct local_status
    {
        local_role role = local_role::world;
        std::string id; // the id it was started with
        bool running = false;
        std::uint32_t process_id = 0; // while running
        std::optional<std::uint32_t> exit_code; // after it exited on its own
    };

    // What ensure() did to one process
    struct local_start
    {
        local_role role = local_role::world;
        std::string id;
        bool restarted = false; // false: started (it wasn't running)
        std::string reason; // "not running", "exited with code 3", "executable changed", "host id changed"
    };

    class local_processes
    {
    public:
        struct callbacks
        {
            // A line of a process's stdout (error = false) or stderr (true), without its line break
            std::function<void(const std::string& source, bool error, std::string line)> line;
            // A process exited without being asked to
            std::function<void(local_role role, const std::string& source, std::uint32_t exit_code)> exited;
        };

        local_processes(local_processes_settings settings, callbacks handlers);
        ~local_processes();

        local_processes(const local_processes&) = delete;
        local_processes& operator=(const local_processes&) = delete;

        // Starts or restarts what needs it (see above). The Driver Host only with a host id; the processes without an
        // executable are left alone. Fails with the first process that couldn't start; the ones before it stay
        // started, and `started` (when given) gets them.
        result<std::vector<local_start>>
            ensure(std::optional<std::string> host_id, std::vector<local_start>* started = nullptr);

        // Ends both
        void stop();

        std::vector<local_status> statuses() const;

        const local_processes_settings& settings() const noexcept
        {
            return settings_;
        }

    private:
        class child;

        result<void> start(local_role role, const std::string& id);

        local_processes_settings settings_;
        callbacks handlers_;
        std::unique_ptr<child> world_;
        std::unique_ptr<child> driver_host_;
    };
} // namespace avis::workbench::simulation

#endif
