#include "ui/error_reporter.h"

#include "rendering/render_system.h"
#include "shaders/renderer_shader_loading.h"

#include "avis/log.h"
#include "avis/rhi/error.h"

#include <QMetaObject>
#include <QVariantMap>

#include <utility>

namespace avis::visualizer::ui
{
    fatal_error_kind classify_graphics_failure(const avis::error& error)
    {
        using rhi::error_kind;
        for (const error_kind kind : { error_kind::unsupported_os,
                                       error_kind::unsupported_hardware,
                                       error_kind::adapter_not_found,
                                       error_kind::debug_layer_unavailable })
        {
            if (rhi::is_error(error, kind))
            {
                return fatal_error_kind::capability;
            }
        }
        if (error.message.starts_with(shaders::shader_loading_step))
        {
            return fatal_error_kind::shaders;
        }
        return fatal_error_kind::startup;
    }

    error_reporter::error_reporter(std::filesystem::path log_file, dependencies dependencies, QObject* const parent) :
        QObject(parent),
        log_file_{ std::move(log_file) },
        dependencies_{ std::move(dependencies) }
    {}

    void error_reporter::report_fatal(const fatal_error_kind kind, std::string message)
    {
        const auto log = log::get("ui");
        if (fatal_)
        {
            log->error("after the fatal error, another: {}", message);
            return;
        }
        log->critical("{}: {}", fatal_error_title(kind).toStdString(), message);
        fatal_ = fatal_error{ .kind = kind, .message = std::move(message), .log_file = log_file_ };

        // Before the dialog, which waits for the user: the scenario is saved even if the process doesn't survive it
        if (kind == fatal_error_kind::device_lost && dependencies_.autosave)
        {
            dependencies_.autosave();
        }
        hide_banner();
        Q_EMIT fatal_changed();

        // From the event loop, not inside the caller (a slot of the renderer bridge, a constructor before exec())
        QMetaObject::invokeMethod(
            this,
            [this]()
            {
                if (dependencies_.show)
                {
                    dependencies_.show(*fatal_);
                }
                if (dependencies_.exit)
                {
                    dependencies_.exit(1);
                }
            },
            Qt::QueuedConnection);
    }

    void error_reporter::show_banner(const QString& message, std::vector<banner_action> actions)
    {
        banner_message_ = message;
        banner_actions_ = std::move(actions);
        banner_shown_ = true;
        log::get("ui")->warn("{}", message.toStdString());
        Q_EMIT banner_changed();
    }

    void error_reporter::hide_banner()
    {
        if (!banner_shown_)
        {
            return;
        }
        banner_shown_ = false;
        banner_message_.clear();
        banner_actions_.clear();
        Q_EMIT banner_changed();
    }

    QVariantList error_reporter::banner_actions() const
    {
        QVariantList actions;
        for (const banner_action& action : banner_actions_)
        {
            actions.push_back(
                QVariantMap{ { QStringLiteral("id"), action.id }, { QStringLiteral("text"), action.text } });
        }
        return actions;
    }

    void error_reporter::triggerBannerAction(const QString& id)
    {
        std::function<void()> run;
        for (const banner_action& action : banner_actions_)
        {
            if (action.id == id)
            {
                run = action.run;
                break;
            }
        }
        hide_banner();
        if (run)
        {
            run();
        }
    }

    void error_reporter::dismissBanner()
    {
        hide_banner();
    }
} // namespace avis::visualizer::ui
