// The World application (docs/design/05-world.md): a headless console process that owns the simulation. main() reads
// the command line and world.yaml, installs the crash handler, starts avis::runtime with console and file logging,
// creates the composition root (world_root: the GPU, its completion thread, the shaders and the components), and waits
// for Ctrl+C or a stop event; then it shuts down in 05 §2.1's order.
//
// Exit codes: 0 after a requested stop, 1 for a startup error, 2 for a command-line error.

#include "world/command_line.h"
#include "world/crash_handler.h"
#include "world/world_configuration.h"
#include "world/world_root.h"

#include "avis/io/error.h"
#include "avis/log.h"
#include "avis/runtime.h"

#include <cstdio>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace
{
    namespace world = avis::world;

    // The long-running threads the World starts itself on the runtime's pool (05 §2.1): the service, the step
    // executor, two request threads, the diagnostics, the GPU completion thread and the world store's two loader
    // threads. The IO threads are the runtime's own.
    constexpr std::size_t world_application_threads = 8;

    // How long a console close, logoff or shutdown waits for main to finish before Windows ends the process anyway
    // (Windows allows about 5 s)
    constexpr DWORD console_close_wait_ms = 4'500;

    // Set by Ctrl+C, Ctrl+Break, closing the console, logoff and shutdown, and by another process through its name,
    // Local\avis_world_stop_<pid> (for a launcher without a console to send Ctrl+C to, 12 §13)
    HANDLE stop_event = nullptr;
    // Set when main has shut down, so a console close waits for it
    HANDLE stopped_event = nullptr;

    BOOL WINAPI console_handler(const DWORD control)
    {
        SetEvent(stop_event);
        if (control == CTRL_CLOSE_EVENT || control == CTRL_LOGOFF_EVENT || control == CTRL_SHUTDOWN_EVENT)
        {
            // Returning lets Windows end the process: give main the time to shut down first
            WaitForSingleObject(stopped_event, console_close_wait_ms);
        }
        return TRUE;
    }

    std::filesystem::path executable_directory()
    {
        std::wstring path(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (length == 0)
            {
                return std::filesystem::current_path();
            }
            if (length < path.size())
            {
                path.resize(length);
                return std::filesystem::path{ path }.parent_path();
            }
            path.resize(path.size() * 2);
        }
    }

    std::string utf8(const std::filesystem::path& path)
    {
        const std::u8string text = path.generic_u8string();
        return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
    }

    void print_error(const std::string_view message)
    {
        std::fputs(std::format("avis_world: {}\n", message).c_str(), stderr);
        std::fflush(stderr);
    }
} // namespace

int wmain(const int argc, wchar_t* argv[])
{
    SetConsoleOutputCP(CP_UTF8);

    // The command line and world.yaml come first: the configuration sets up the runtime (01 §8)
    const std::vector<std::wstring> arguments(argv + (argc > 0 ? 1 : 0), argv + argc);
    const avis::result<world::command_line_options> options = world::parse_command_line(arguments);
    if (!options)
    {
        print_error(options.error().message);
        return 2;
    }
    if (options->help)
    {
        std::fputs(world::usage().data(), stdout);
        return 0;
    }

    const std::filesystem::path directory = executable_directory();
    const std::filesystem::path configuration_path =
        options->configuration.value_or(world::default_configuration_path(directory));
    avis::result<world::world_configuration> loaded = world::load_world_configuration(configuration_path);
    bool using_defaults = false;
    if (!loaded)
    {
        // Without --configuration, a missing world.yaml next to the executable means the defaults
        if (options->configuration || !avis::io::is_error(loaded.error(), avis::io::error_kind::not_found))
        {
            print_error(loaded.error().message);
            return 1;
        }
        loaded = world::world_configuration{};
        world::resolve_paths(*loaded, directory);
        using_defaults = true;
    }
    world::world_configuration configuration = world::apply_command_line(std::move(*loaded), *options);
    const bool debugger_present = IsDebuggerPresent() != FALSE;
    configuration.debug.enabled = world::debug_mode(configuration, debugger_present);

    // Minidumps go next to the log (05 §11)
    const std::filesystem::path log_directory =
        configuration.runtime.logging.file ? configuration.runtime.logging.file->parent_path() : directory / "logs";
    world::install_crash_handler(log_directory);

    stop_event =
        CreateEventW(nullptr, TRUE, FALSE, std::format(L"Local\\avis_world_stop_{}", GetCurrentProcessId()).c_str());
    stopped_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop_event == nullptr || stopped_event == nullptr || !SetConsoleCtrlHandler(console_handler, TRUE))
    {
        print_error(std::format("couldn't set up the stop signal (error {})", GetLastError()));
        return 1;
    }

    // Logging, thread pool, IO and the parallel pool, for the whole of main
    avis::runtime_configuration runtime_configuration = configuration.runtime;
    runtime_configuration.application_threads = world_application_threads;
    std::optional<avis::runtime> runtime;
    try
    {
        runtime.emplace(runtime_configuration);
    }
    catch (const avis::runtime_error& error)
    {
        print_error(std::format("failed to start the runtime: {}", error.error()));
        return 1;
    }

    const auto log = avis::log::get("world");
    if (using_defaults)
    {
        log->warn("no configuration at {}: using the defaults", utf8(configuration_path));
    }
    else
    {
        log->info("loaded the configuration {}", utf8(configuration_path));
    }
    log->info(
        "World '{}' starting (process {}); logging to {}",
        configuration.world_id,
        GetCurrentProcessId(),
        configuration.runtime.logging.file ? utf8(*configuration.runtime.logging.file) : std::string{ "no file" });
    if (configuration.world_roots.empty())
    {
        log->warn("worlds.roots is empty: the World has no worlds to offer");
    }
    for (const std::filesystem::path& root : configuration.world_roots)
    {
        log->info("world asset root {}", utf8(root));
    }
    for (const std::filesystem::path& root : configuration.dataset_roots)
    {
        log->info("dataset root {}", utf8(root));
    }
    if (configuration.debug.enabled)
    {
        log->warn(
            "debug mode{}: the Zenoh lease is {} s, and the Workbench relaxes its timeouts",
            debugger_present ? " (started under a debugger)" : "",
            configuration.debug.zenoh_lease.count() / 1000);
    }
    if (options->record_hashes)
    {
        log->info("recording each step's hashes in {}", utf8(*options->record_hashes));
    }

    // The GPU, the shaders and the components (05 §2.2). A missing or broken shader manifest ends the process
    // (05 §12); a GPU without the World's features doesn't (01 §6.3).
    auto root = world::world_root::create(
        configuration,
        { .shader_directory = world::default_shader_directory(directory), .record_hashes = options->record_hashes });
    if (!root)
    {
        log->critical("startup failed: {}", root.error().message);
        if (!configuration.runtime.logging.console)
        {
            print_error(root.error().message);
        }
        return 1;
    }

    log->info("World '{}' running; Ctrl+C stops it", configuration.world_id);
    WaitForSingleObject(stop_event, INFINITE);

    // 05 §2.1: the components stop their threads, then the GPU goes idle and its completion thread stops, then the
    // device (world_root's destructor); then the runtime
    log->info("World '{}' stopping", configuration.world_id);
    root->reset();
    runtime.reset();

    SetEvent(stopped_event);
    return 0;
}
