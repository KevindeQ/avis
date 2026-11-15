#include "command_line.h"
#include "configuration/visualizer_configuration.h"
#include "log_location.h"
#include "ui/fatal_error_dialog.h"
#include "ui/viewport_renderer.h"
#include "visualizer_driver.h"

#include "avis/log.h"
#include "avis/runtime.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>

#include <cstdio>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The command line (CommandLineToArgvW)
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

// After Windows.h
#include <shellapi.h>

namespace
{
    namespace visualizer = avis::visualizer;

    // The command line's arguments as UTF-16, without the program name: argv is in the ANSI code page, which can't
    // hold every path
    std::vector<std::wstring> command_line_arguments()
    {
        int count = 0;
        wchar_t** const arguments = CommandLineToArgvW(GetCommandLineW(), &count);
        std::vector<std::wstring> result;
        if (arguments != nullptr)
        {
            for (int index = 1; index < count; ++index)
            {
                result.emplace_back(arguments[index]);
            }
            LocalFree(arguments);
        }
        return result;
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
        const std::u8string text = path.u8string();
        return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
    }

    // An error before the QML engine exists: on stderr, and in the fatal-error dialog (12 §7) since the Visualizer has
    // no console. Nothing is logged yet, so the dialog names no log.
    void report_startup_error(const visualizer::ui::fatal_error_kind kind, const std::string_view message)
    {
        std::fputs(std::format("avis: {}\n", message).c_str(), stderr);
        visualizer::ui::show_fatal_error_dialog({ .kind = kind, .message = std::string{ message } });
    }
} // namespace

int main(int argc, char* argv[])
{
    // The command line and visualizer.yaml come first: the configuration sets up the runtime (01 §8)
    const std::vector<std::wstring> arguments = command_line_arguments();
    const avis::result<visualizer::command_line_options> options = visualizer::parse_command_line(arguments);
    if (!options)
    {
        report_startup_error(visualizer::ui::fatal_error_kind::configuration, options.error().message);
        return 1;
    }
    const std::filesystem::path configuration_path =
        options->configuration.value_or(visualizer::configuration::default_configuration_path(executable_directory()));

    avis::result<visualizer::configuration::loaded_configuration> loaded =
        visualizer::configuration::load_visualizer_configuration(configuration_path);
    if (!loaded)
    {
        report_startup_error(visualizer::ui::fatal_error_kind::configuration, loaded.error().message);
        return 1;
    }

    // Logging, thread pool, IO and the parallel pool, for the whole of main
    avis::runtime_configuration runtime_configuration = loaded->configuration.runtime;
    runtime_configuration.application_threads = 1; // simulation; the renderer is a sender chain
    visualizer_log::file_path() =
        visualizer::configuration::resolve_log_file(loaded->configuration, executable_directory());
    runtime_configuration.logging.file = visualizer_log::file_path();

    std::optional<avis::runtime> runtime;
    try
    {
        runtime.emplace(runtime_configuration);
    }
    catch (const avis::runtime_error& error)
    {
        report_startup_error(
            visualizer::ui::fatal_error_kind::startup, std::format("failed to start the runtime: {}", error.error()));
        return 1;
    }

    const auto log = avis::log::get("ui");
    if (loaded->created)
    {
        if (loaded->save_failure)
        {
            log->warn(
                "no configuration at {}: using the defaults, which could not be written: {}",
                utf8(configuration_path),
                loaded->save_failure->message);
        }
        else
        {
            log->info("no configuration at {}: wrote the defaults there", utf8(configuration_path));
        }
    }
    else
    {
        log->info("loaded the configuration {}", utf8(configuration_path));
    }

    // Qt Quick renders with Direct3D 12, on its own QRhi; the Avis renderer joins it on the same adapter (12 §3.2)
    QQuickWindow::setGraphicsApi(QSGRendererInterface::GraphicsApi::Direct3D12);

    // Before Qt's device exists: turning the debug layer on later would remove it
    const visualizer::rendering::render_settings& render = loaded->configuration.render;
    if (const auto unavailable = visualizer::ui::enable_graphics_debugging(render.debug_layer, render.gpu_validation))
    {
        log->warn("the D3D12 debug layer could not be turned on: {}", unavailable->toStdString());
    }

    QGuiApplication app(argc, argv);

    // Where QSettings keeps the window geometry and panel layout (12 §8): HKCU\Software\Avis\Visualizer
    QCoreApplication::setOrganizationName("Avis");
    QCoreApplication::setApplicationName("Visualizer");

    // The controller, which QML reaches as the VisualizerDriver singleton; it outlives the engine. A fatal error ends
    // the event loop with exit code 1 after its dialog (12 §7).
    visualizer_driver driver{ std::move(loaded->configuration), configuration_path, options->demo_scene };

    QQmlApplicationEngine engine;
    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreationFailed,
        &app,
        []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);
    // Graphics start on Qt's adapter once the window's scene graph exists (12 §3.2), so the window is watched as soon
    // as QML creates it, before the event loop shows it
    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreated,
        &app,
        [&driver](QObject* object, const QUrl&)
        {
            if (auto* const window = qobject_cast<QQuickWindow*>(object); window != nullptr)
            {
                driver.watch_window(*window);
            }
        });
    engine.load(QUrl{ "qrc:///avis/imports/Avis/Visualizer/main.qml" });

    return app.exec();
}
