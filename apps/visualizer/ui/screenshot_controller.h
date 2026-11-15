#ifndef AVIS_VISUALIZER_UI_SCREENSHOT_CONTROLLER_H
#define AVIS_VISUALIZER_UI_SCREENSHOT_CONTROLLER_H

// Screenshots (docs/design/12-visualizer.md §6.3, 11 §12.1), from File → Screenshot, the viewport's toolbar button and
// the shortcuts:
// - Viewport (F12): the renderer captures the main view at its pixel size, with the debug blit when *Include debug
//   view* is ticked (rendering::screenshot_request, mode viewport).
// - Custom resolution (Shift+F12): the renderer renders a temporary view at the dialog's size with 8 sub-frames. The
//   size and the tick are kept as visualizer.yaml's screenshots.custom and screenshots.include_debug_view.
// - Window with UI (Ctrl+F12): QQuickWindow::grabWindow() on the GUI thread; a parallel worker encodes the PNG with
//   the renderer's encoder and writes it with the IO layer's atomic replace.
//
// Files are named avis-<scenario>-step<k>-<yyyyMMdd-HHmmss>.png (11 §12.1) in screenshots.folder, and carry the
// metadata the controller is given (the simulation status, the camera, the render settings). Each result is a toast
// (toast_requested, with Open and Show in folder for a written file) and a log record. GUI thread only.

#include "configuration/visualizer_configuration.h"
#include "rendering/screenshot_capture.h"

#include <exec/async_scope.hpp>
#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

class QQuickWindow;

namespace avis::visualizer::ui
{
    // "avis-<scenario>-step<k>-<yyyyMMdd-HHmmss>.png", the scenario's characters outside [A-Za-z0-9._-] replaced by
    // '_' ("untitled" when it's empty)
    QString screenshot_file_name(std::string_view scenario, std::uint64_t step, const QDateTime& time);

    // screenshots.folder, or the user's Pictures folder's Avis when it's empty
    std::filesystem::path screenshot_folder(const std::filesystem::path& configured);

    // `folder / name`, or with "-2", "-3", … before the extension when that file exists or is `taken`
    std::filesystem::path unique_screenshot_path(
        const std::filesystem::path& folder, const QString& name, const std::set<std::filesystem::path>& taken = {});

    class screenshot_controller final : public QObject
    {
        Q_OBJECT
        // The custom dialog's last used size, and Include debug view
        Q_PROPERTY(int customWidth READ custom_width NOTIFY settings_changed)
        Q_PROPERTY(int customHeight READ custom_height NOTIFY settings_changed)
        Q_PROPERTY(bool includeDebugView READ include_debug_view WRITE set_include_debug_view NOTIFY settings_changed)
        // The custom dialog's presets: { width, height, label }
        Q_PROPERTY(QVariantList presets READ presets CONSTANT)
        Q_PROPERTY(int maximumWidth READ maximum_width CONSTANT)
        Q_PROPERTY(int maximumHeight READ maximum_height CONSTANT)
        // Where the files go
        Q_PROPERTY(QString folder READ folder NOTIFY settings_changed)

    public:
        struct dependencies
        {
            // Posts a request to the renderer (frame_loop::request_screenshot); false without graphics
            std::function<bool(rendering::screenshot_request)> request;
            // What the next file records: the scenario, step, time, Driver and render settings; the camera pose too,
            // for a window screenshot (the renderer fills it for its own)
            std::function<rendering::screenshot_metadata(bool window)> metadata;
            // Writes the changed settings back (visualizer.yaml)
            std::function<void(const configuration::screenshot_settings&)> save;
        };

        screenshot_controller(
            configuration::screenshot_settings settings, dependencies dependencies, QObject* parent = nullptr);

        // Waits for the window screenshots being written
        ~screenshot_controller() override;

        screenshot_controller(const screenshot_controller&) = delete;
        screenshot_controller& operator=(const screenshot_controller&) = delete;

        // The window Ctrl+F12 grabs
        void set_window(QQuickWindow* window);

        // The renderer's results (renderer_bridge::take_screenshots)
        void add_results(const std::vector<rendering::screenshot_result>& results);

        const configuration::screenshot_settings& settings() const noexcept
        {
            return settings_;
        }

        Q_INVOKABLE void captureViewport();
        // Keeps the size and the tick as the last used ones
        Q_INVOKABLE void captureCustom(int width, int height, bool include_debug_view);
        Q_INVOKABLE void captureWindow();

        // The toast's actions
        Q_INVOKABLE void openFile(const QString& path) const;
        Q_INVOKABLE void showInFolder(const QString& path) const;

        int custom_width() const noexcept
        {
            return static_cast<int>(settings_.custom.width);
        }

        int custom_height() const noexcept
        {
            return static_cast<int>(settings_.custom.height);
        }

        bool include_debug_view() const noexcept
        {
            return settings_.include_debug_view;
        }

        void set_include_debug_view(bool include);

        static QVariantList presets();

        static int maximum_width() noexcept
        {
            return static_cast<int>(rendering::maximum_screenshot_width);
        }

        static int maximum_height() noexcept
        {
            return static_cast<int>(rendering::maximum_screenshot_height);
        }

        QString folder() const;

    Q_SIGNALS:
        void settings_changed();
        // A screenshot was written (`path` set) or failed (`failed`, `path` empty)
        void toast_requested(const QString& message, const QString& path, bool failed);

    private:
        enum class kind : std::uint8_t
        {
            viewport,
            custom,
            window,
        };

        // A path for a new file, its folder created; empty after a toast when the folder can't be created
        std::filesystem::path next_path(const rendering::screenshot_metadata& metadata, kind what);
        void request(rendering::screenshot_request request, kind what);
        void report(kind what, const std::filesystem::path& path, const std::optional<error>& failure);

        configuration::screenshot_settings settings_;
        dependencies dependencies_;
        QPointer<QQuickWindow> window_;
        std::uint64_t next_id_ = 1;
        std::map<std::uint64_t, kind> requested_; // the renderer's requests in flight
        std::set<std::filesystem::path> pending_paths_; // named but not reported yet
        exec::async_scope writes_; // the window screenshots' encodes and writes
    };
} // namespace avis::visualizer::ui

#endif
