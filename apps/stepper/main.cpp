// The headless stepper (docs/design/13-build-and-quality.md §6, docs/tasks/21-stepper-and-milestone-1.md §21.1): binds
// a World and the scenario's hosts, loads the run and steps it as fast as it goes, for determinism tests and CI. main()
// reads the command line and stepper.yaml, starts avis::runtime, and runs the stepper (stepper_run.h).
//
// Exit codes: stepper_run.h's exit_code. A failure's text goes to the console, also when the log doesn't.

#include "application/executable.h"
#include "stepper/command_line.h"
#include "stepper/stepper_configuration.h"
#include "stepper/stepper_run.h"

#include "avis/io/error.h"
#include "avis/log.h"
#include "avis/runtime.h"

#include <chrono>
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
    namespace stepper = avis::stepper;

    constexpr std::string_view program = "avis_stepper";

    // The connection thread (stepper_session), on the runtime's pool
    constexpr std::size_t stepper_application_threads = 2;

    int code_of(const stepper::exit_code code)
    {
        return static_cast<int>(code);
    }
} // namespace

int wmain(const int argc, wchar_t* argv[])
{
    SetConsoleOutputCP(CP_UTF8);

    const std::vector<std::wstring> arguments(argv + (argc > 0 ? 1 : 0), argv + argc);
    const avis::result<stepper::command_line_options> options = stepper::parse_command_line(arguments);
    if (!options)
    {
        application::print_error(program, options.error().message);
        std::fputs(stepper::usage().data(), stderr);
        return code_of(stepper::exit_code::command_line);
    }
    if (options->help)
    {
        std::fputs(stepper::usage().data(), stdout);
        return code_of(stepper::exit_code::ok);
    }

    // stepper.yaml: --configuration, or next to the executable when it's there
    const std::filesystem::path default_path =
        application::executable_directory() / stepper::stepper_configuration::default_file_name;
    avis::result<stepper::stepper_configuration> configuration =
        stepper::load_stepper_configuration(options->configuration.value_or(default_path));
    if (!configuration)
    {
        if (options->configuration || !avis::io::is_error(configuration.error(), avis::io::error_kind::not_found))
        {
            application::print_error(program, configuration.error().message);
            return code_of(stepper::exit_code::startup);
        }
        configuration = stepper::stepper_configuration{};
    }
    if (options->level)
    {
        configuration->runtime.logging.default_level = *options->level;
        configuration->runtime.logging.levels.clear();
    }

    avis::runtime_configuration runtime_configuration = configuration->runtime;
    runtime_configuration.application_threads = stepper_application_threads;
    std::optional<avis::runtime> runtime;
    try
    {
        runtime.emplace(runtime_configuration);
    }
    catch (const avis::runtime_error& error)
    {
        application::print_error(program, std::format("failed to start the runtime: {}", error.error()));
        return code_of(stepper::exit_code::startup);
    }

    const auto log = avis::log::get("stepper");
    log->info("stepper: running {}", application::utf8(options->scenario));
    const stepper::run_outcome outcome = stepper::run_stepper(*options, *configuration);
    if (outcome.code == stepper::exit_code::ok)
    {
        const double seconds = std::chrono::duration<double>(outcome.stepping_time).count();
        log->info(
            "stepper: stopped after {} committed step(s): {}; stepping took {:.2f} s ({:.1f} steps/s)",
            outcome.committed,
            outcome.message,
            seconds,
            seconds > 0.0 ? static_cast<double>(outcome.committed) / seconds : 0.0);
    }
    else
    {
        log->error("stepper: {}", outcome.message);
        if (!configuration->runtime.logging.console)
        {
            application::print_error(program, outcome.message);
        }
    }
    return code_of(outcome.code);
}
