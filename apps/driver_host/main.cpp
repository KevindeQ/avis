// The Driver Host application (docs/design/05a-driver-host.md): a headless console process that runs one driving model
// and owns its vehicle's pose. main() reads the command line and driver_host.yaml, installs the crash handler, starts
// avis::runtime with console and file logging, creates driver_host_root, and waits for Ctrl+C or a stop event.
//
// Exit codes: 0 after a requested stop, 1 for a startup error, 2 for a command-line error.

#include "application/crash_handler.h"
#include "application/executable.h"
#include "application/stop_signal.h"
#include "driver_host/command_line.h"
#include "driver_host/driver_host_configuration.h"
#include "driver_host/driver_host_root.h"

#include "avis/io/error.h"
#include "avis/log.h"
#include "avis/runtime.h"

#include <cstdio>
#include <filesystem>
#include <format>
#include <optional>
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
    namespace driver_host = avis::driver_host;

    constexpr std::string_view program = "avis_driver_host";

    // The long-running threads the host starts itself on the runtime's pool (05a §10.1): the service, the step
    // executor, the watchdog and the diagnostics publisher. The IO thread is the runtime's own.
    constexpr std::size_t driver_host_application_threads = 4;
} // namespace

int wmain(const int argc, wchar_t* argv[])
{
    SetConsoleOutputCP(CP_UTF8);

    // The command line and driver_host.yaml come first: the configuration sets up the runtime (01 §8)
    const std::vector<std::wstring> arguments(argv + (argc > 0 ? 1 : 0), argv + argc);
    const avis::result<driver_host::command_line_options> options = driver_host::parse_command_line(arguments);
    if (!options)
    {
        application::print_error(program, options.error().message);
        return 2;
    }
    if (options->help)
    {
        std::fputs(driver_host::usage().data(), stdout);
        return 0;
    }

    const std::filesystem::path directory = application::executable_directory();
    const std::filesystem::path configuration_path =
        options->configuration.value_or(driver_host::default_configuration_path(directory));
    avis::result<driver_host::driver_host_configuration> loaded =
        driver_host::load_driver_host_configuration(configuration_path);
    bool using_defaults = false;
    if (!loaded)
    {
        // Without --configuration, a missing driver_host.yaml next to the executable means the defaults
        if (options->configuration || !avis::io::is_error(loaded.error(), avis::io::error_kind::not_found))
        {
            application::print_error(program, loaded.error().message);
            return 1;
        }
        loaded = driver_host::driver_host_configuration{};
        driver_host::resolve_paths(*loaded, directory);
        using_defaults = true;
    }
    driver_host::driver_host_configuration configuration =
        driver_host::apply_command_line(std::move(*loaded), *options);
    const bool debugger_present = IsDebuggerPresent() != FALSE;
    configuration.debug.enabled = driver_host::debug_mode(configuration, debugger_present);

    // Minidumps go next to the log (05a §8)
    const std::filesystem::path log_directory =
        configuration.runtime.logging.file ? configuration.runtime.logging.file->parent_path() : directory / "logs";
    application::install_crash_handler(program, log_directory, "driver_host");

    // Destroyed last: a console close waits for it
    const avis::result<application::stop_signal> stop = application::stop_signal::install(program);
    if (!stop)
    {
        application::print_error(program, stop.error().message);
        return 1;
    }

    // Logging, thread pool, IO and the parallel pool, for the whole of main
    avis::runtime_configuration runtime_configuration = configuration.runtime;
    runtime_configuration.application_threads = driver_host_application_threads;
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

    const auto log = avis::log::get("driver_host");
    if (using_defaults)
    {
        log->warn("no configuration at {}: using the defaults", application::utf8(configuration_path));
    }
    else
    {
        log->info("loaded the configuration {}", application::utf8(configuration_path));
    }
    log->info(
        "Driver Host '{}' starting (process {}); logging to {}",
        configuration.host_id,
        GetCurrentProcessId(),
        configuration.runtime.logging.file ? application::utf8(*configuration.runtime.logging.file) :
                                             std::string{ "no file" });
    if (configuration.debug.enabled)
    {
        log->warn(
            "debug mode{}: the Zenoh lease is {} s, hangs aren't dumped, and nobody times out on this host",
            debugger_present ? " (started under a debugger)" : "",
            configuration.debug.zenoh_lease.count() / 1000);
    }
    if (options->record_hashes)
    {
        log->info("recording each step's hashes in {}", application::utf8(*options->record_hashes));
    }

    // The session, the executor and the service (05a §10)
    auto root = driver_host::driver_host_root::create(
        configuration, { .dump_directory = log_directory, .record_hashes = options->record_hashes });
    if (!root)
    {
        log->critical("startup failed: {}", root.error().message);
        if (!configuration.runtime.logging.console)
        {
            application::print_error(program, root.error().message);
        }
        return 1;
    }

    log->info("Driver Host '{}' running; Ctrl+C stops it", configuration.host_id);
    stop->wait();

    log->info("Driver Host '{}' stopping", configuration.host_id);
    root->reset();
    runtime.reset();
    return 0;
}
