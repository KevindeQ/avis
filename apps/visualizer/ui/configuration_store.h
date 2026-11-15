#ifndef AVIS_VISUALIZER_UI_CONFIGURATION_STORE_H
#define AVIS_VISUALIZER_UI_CONFIGURATION_STORE_H

// visualizer.yaml while the Visualizer runs (docs/design/12-visualizer.md §8): the configuration main() loaded, and
// what the UI changes in it, written back on change and on exit. The Render menu's choices, the View menu's toggles
// (ui.view), the screenshots section, the recent files and the last Driver all go through update(). A change starts a
// short timer, so a burst of changes (dragging the exposure slider) is one write; flush() writes at once, and the
// destructor flushes. Window geometry and panel layout aren't here: they're per-user, in QSettings (main.qml).
//
// Writes are synchronous (save_visualizer_configuration, a small file renamed over the old one). A failed write is
// logged once until a write succeeds again, and the change stays pending for the next one. GUI thread only.

#include "configuration/visualizer_configuration.h"

#include "avis/error.h"

#include <QObject>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>

namespace avis::visualizer::ui
{
    class configuration_store final : public QObject
    {
        Q_OBJECT
        // File → Recent: ui.recent_files, most recent first, as native paths
        Q_PROPERTY(QStringList recentFiles READ recent_files NOTIFY recent_files_changed)

    public:
        using writer = std::function<result<void>(
            const configuration::visualizer_configuration& configuration, const std::filesystem::path&)>;

        // How long a change waits for the next one before it's written
        static constexpr std::chrono::milliseconds default_delay{ 500 };

        // An empty `path` writes nothing (the changes are only kept in memory). `write` is
        // save_visualizer_configuration unless a test gives another.
        configuration_store(
            configuration::visualizer_configuration configuration,
            std::filesystem::path path,
            std::chrono::milliseconds delay = default_delay,
            writer write = {},
            QObject* parent = nullptr);

        // flush()
        ~configuration_store() override;

        configuration_store(const configuration_store&) = delete;
        configuration_store& operator=(const configuration_store&) = delete;

        const configuration::visualizer_configuration& configuration() const noexcept
        {
            return configuration_;
        }

        const std::filesystem::path& path() const noexcept
        {
            return path_;
        }

        // Applies `change` to the configuration; when that changed it, schedules a write
        void update(const std::function<void(configuration::visualizer_configuration&)>& change);

        // Writes now when a change is pending; true when nothing is left to write
        bool flush();

        // Whether a change waits for its write
        bool pending() const noexcept
        {
            return pending_;
        }

        // add_recent_file on ui.recent_files (a scenario opened or saved, 12.20)
        void add_recent_file(const std::filesystem::path& file);

        // ui.last_driver: the Driver connected last (Part B)
        void set_last_driver(const std::string& driver_id);

        QStringList recent_files() const;

        // File → Recent → Clear
        Q_INVOKABLE void clearRecentFiles();

    Q_SIGNALS:
        void recent_files_changed();

    private:
        configuration::visualizer_configuration configuration_;
        std::filesystem::path path_;
        writer write_;
        QTimer timer_;
        bool pending_ = false;
        bool failing_ = false; // the last write failed and was logged
    };
} // namespace avis::visualizer::ui

#endif
