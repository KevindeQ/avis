#ifndef AVIS_VISUALIZER_UI_ERROR_REPORTER_H
#define AVIS_VISUALIZER_UI_ERROR_REPORTER_H

// Error presentation (docs/design/12-visualizer.md §7):
// - Fatal errors: the startup failures and a lost device. The first one is logged and wins; for a lost device the
//   scenario is autosaved first (the autosave hook, a no-op until the scenario model, 12.20). Then, from the event
//   loop, the fatal-error dialog (fatal_error_dialog.h) and a controlled exit with code 1: the event loop ends and
//   main() tears everything down in the shutdown order of 12 §3.4.
// - The banner: a non-modal message over the viewport with actions (Banner.qml), for errors the Visualizer can go on
//   after. Part B's lockstep failures use it (Retry step, Reload plug-ins, Stop; 12.19). Showing one replaces the one
//   shown; an action hides it, then runs.
//
// GUI thread only.

#include "ui/fatal_error_dialog.h"

#include "avis/error.h"

#include <QObject>
#include <QString>
#include <QVariantList>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace avis::visualizer::ui
{
    // What a render_system::create failure is (12 §7, §10.3): capability for the RHI's gate (unsupported OS or
    // hardware, no adapter, no debug layer), shaders for the shader-loading step, startup for the rest
    fatal_error_kind classify_graphics_failure(const avis::error& error);

    class error_reporter final : public QObject
    {
        Q_OBJECT
        // A fatal error was reported: the Visualizer is closing
        Q_PROPERTY(bool fatal READ has_fatal NOTIFY fatal_changed)
        Q_PROPERTY(bool bannerShown READ banner_shown NOTIFY banner_changed)
        Q_PROPERTY(QString bannerMessage READ banner_message NOTIFY banner_changed)
        // The banner's buttons: { id, text }, in order
        Q_PROPERTY(QVariantList bannerActions READ banner_actions NOTIFY banner_changed)

    public:
        struct banner_action
        {
            QString id;
            QString text;
            std::function<void()> run;
        };

        struct dependencies
        {
            // Saves a dirty scenario before a lost device closes the Visualizer (12.20)
            std::function<void()> autosave;
            // The dialog: show_fatal_error_dialog over the window
            std::function<void(const fatal_error&)> show;
            // Ends the event loop: QCoreApplication::exit
            std::function<void(int code)> exit;
        };

        // `log_file` is the path the dialog names
        error_reporter(std::filesystem::path log_file, dependencies dependencies, QObject* parent = nullptr);

        // The first one is logged, autosaves for device_lost, then shows the dialog and exits with 1 from the event
        // loop. Later ones are logged only.
        void report_fatal(fatal_error_kind kind, std::string message);

        bool has_fatal() const noexcept
        {
            return fatal_.has_value();
        }

        const std::optional<fatal_error>& fatal() const noexcept
        {
            return fatal_;
        }

        // Replaces the banner shown
        void show_banner(const QString& message, std::vector<banner_action> actions);
        void hide_banner();

        bool banner_shown() const noexcept
        {
            return banner_shown_;
        }

        QString banner_message() const
        {
            return banner_message_;
        }

        QVariantList banner_actions() const;

        // A banner button: hides the banner, then runs the action. An unknown id hides it only.
        Q_INVOKABLE void triggerBannerAction(const QString& id);
        // The banner's close button
        Q_INVOKABLE void dismissBanner();

    Q_SIGNALS:
        void fatal_changed();
        void banner_changed();

    private:
        std::filesystem::path log_file_;
        dependencies dependencies_;
        std::optional<fatal_error> fatal_;
        bool banner_shown_ = false;
        QString banner_message_;
        std::vector<banner_action> banner_actions_;
    };
} // namespace avis::visualizer::ui

#endif
