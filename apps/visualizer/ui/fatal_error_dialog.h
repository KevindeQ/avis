#ifndef AVIS_VISUALIZER_UI_FATAL_ERROR_DIALOG_H
#define AVIS_VISUALIZER_UI_FATAL_ERROR_DIALOG_H

// The one dialog for the errors the Visualizer can't go on after (docs/design/12-visualizer.md §7): the startup
// failures (the configuration, the capability gate, the shaders, anything else that keeps graphics or the simulation
// from starting) and a lost device. It shows the message (file, line and key path for a manifest or the configuration,
// as their errors carry them) and the log's path; the caller exits after it.
//
// It's a native modal message box, not QML: Qt Quick renders on the same D3D12 device as the renderer (D3D12 keeps one
// device per adapter in a process), so after a device loss a QML dialog may never draw, and a configuration error comes
// before the QML engine exists. A message box needs neither.

#include <QString>

#include <cstdint>
#include <filesystem>
#include <string>

class QWindow;

namespace avis::visualizer::ui
{
    enum class fatal_error_kind : std::uint8_t
    {
        configuration, // visualizer.yaml or the command line (12.1)
        capability, // the RHI's capability gate (09 §4.4): the OS, the GPU or its driver, the debug layer
        shaders, // manifest.yaml, a blob, a hash (12 §10.3)
        startup, // any other failure starting graphics or the simulation thread
        device_lost, // the renderer's device was removed while running (11 §2.4)
    };

    struct fatal_error
    {
        fatal_error_kind kind = fatal_error_kind::startup;
        std::string message; // UTF-8
        std::filesystem::path log_file; // empty: nothing was logged (a configuration error comes before the log)
    };

    // The dialog's title for each kind, for example "The graphics device was lost"
    QString fatal_error_title(fatal_error_kind kind);

    // The dialog's text: the message, the log's path, and that the Visualizer closes
    QString fatal_error_text(const fatal_error& error);

    // Shows the dialog and returns once it's closed. Modal to `owner` when given, otherwise to the application's
    // windows. Works before QGuiApplication exists.
    void show_fatal_error_dialog(const fatal_error& error, QWindow* owner = nullptr);
} // namespace avis::visualizer::ui

#endif
