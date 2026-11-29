// The World application (docs/design/05-world.md): a headless console process that owns the simulation. main() reads
// the command line and world.yaml, installs the crash handler, starts avis::runtime with console and file logging,
// creates the composition root (world_root: the GPU, its completion thread, the shaders and the components), and waits
// for Ctrl+C or a stop event; then it shuts down in 05 §2.1's order.
//
// Exit codes: 0 after a requested stop, 1 for a startup error, 2 for a command-line error.

#include "application/crash_handler.h"
#include "application/executable.h"
#include "application/stop_signal.h"
#include "world/command_line.h"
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
    namespace application = avis::application;
    namespace world = avis::world;

    constexpr std::string_view program = "avis_world";

    // The long-running threads the World starts itself on the runtime's pool (05 §2.1): the service, the step
    // executor, two request threads, the diagnostics, the GPU completion thread and the world store's two loader
    // threads. The IO threads are the runtime's own.
    constexpr std::size_t world_application_threads = 8;
} // namespace

int wmain(const int argc, wchar_t* argv[])
{
    SetConsoleOutputCP(CP_UTF8);

    // The command line and world.yaml come first: the configuration sets up the runtime (01 §8)
    const std::vector<std::wstring> arguments(argv + (argc > 0 ? 1 : 0), argv + argc);
    const avis::result<world::command_line_options> options = world::parse_command_line(arguments);
    if (!options)
    {
        application::print_error(program, options.error().message);
        return 2;
    }
    if (options->help)
    {
        std::fputs(world::usage().data(), stdout);
        return 0;
    }

    const std::filesystem::path directory = application::executable_directory();
    const std::filesystem::path configuration_path =
        options->configuration.value_or(world::default_configuration_path(directory));
    avis::result<world::world_configuration> loaded = world::load_world_configuration(configuration_path);
    bool using_defaults = false;
    if (!loaded)
    {
        // Without --configuration, a missing world.yaml next to the executable means the defaults
        if (options->configuration || !avis::io::is_error(loaded.error(), avis::io::error_kind::not_found))
        {
            application::print_error(program, loaded.error().message);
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
    application::install_crash_handler(program, log_directory, "world");

    // Destroyed last: a console close waits for it
    const avis::result<application::stop_signal> stop = application::stop_signal::install(program);
    if (!stop)
    {
        application::print_error(program, stop.error().message);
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
        application::print_error(program, std::format("failed to start the runtime: {}", error.error()));
        return 1;
    }

    const auto log = avis::log::get("world");
    if (using_defaults)
    {
        log->warn("no configuration at {}: using the defaults", application::utf8(configuration_path));
    }
    else
    {
        log->info("loaded the configuration {}", application::utf8(configuration_path));
    }
    log->info(
        "World '{}' starting (process {}); logging to {}",
        configuration.world_id,
        GetCurrentProcessId(),
        configuration.runtime.logging.file ? application::utf8(*configuration.runtime.logging.file) :
                                             std::string{ "no file" });
    if (configuration.world_roots.empty())
    {
        log->warn("worlds.roots is empty: the World has no worlds to offer");
    }
    for (const std::filesystem::path& root : configuration.world_roots)
    {
        log->info("world asset root {}", application::utf8(root));
    }
    for (const std::filesystem::path& root : configuration.dataset_roots)
    {
        log->info("dataset root {}", application::utf8(root));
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
        log->info("recording each step's hashes in {}", application::utf8(*options->record_hashes));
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
            application::print_error(program, root.error().message);
        }
        return 1;
    }

    log->info("World '{}' running; Ctrl+C stops it", configuration.world_id);
    stop->wait();

    // 05 §2.1: the components stop their threads, then the GPU goes idle and its completion thread stops, then the
    // device (world_root's destructor); then the runtime
    log->info("World '{}' stopping", configuration.world_id);
    root->reset();
    runtime.reset();
    return 0;
}
