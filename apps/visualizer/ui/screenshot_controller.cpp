#include "ui/screenshot_controller.h"

#include "avis/io/error.h"
#include "avis/io/file_operations.h"
#include "avis/log.h"
#include "avis/threading/parallel_helpers.h"

#include <QDesktopServices>
#include <QDir>
#include <QImage>
#include <QMetaObject>
#include <QProcess>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QUrl>
#include <QVariantMap>
#include <stdexec/execution.hpp>

#include <cstddef>
#include <cstring>
#include <format>
#include <system_error>
#include <utility>

namespace avis::visualizer::ui
{
    namespace
    {
        QString path_text(const std::filesystem::path& path)
        {
            return QString::fromStdWString(path.wstring());
        }

        QString kind_text(const bool custom, const bool window)
        {
            return window ? QStringLiteral("Window screenshot") :
                   custom ? QStringLiteral("Custom resolution screenshot") :
                            QStringLiteral("Viewport screenshot");
        }
    } // namespace

    QString screenshot_file_name(const std::string_view scenario, const std::uint64_t step, const QDateTime& time)
    {
        QString name;
        for (const char character : scenario)
        {
            const bool kept = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                              (character >= '0' && character <= '9') || character == '.' || character == '_' ||
                              character == '-';
            name += kept ? QChar::fromLatin1(character) : QChar{ '_' };
        }
        if (name.isEmpty())
        {
            name = QStringLiteral("untitled");
        }
        return QStringLiteral("avis-%1-step%2-%3.png")
            .arg(name)
            .arg(step)
            .arg(time.toString(QStringLiteral("yyyyMMdd-HHmmss")));
    }

    std::filesystem::path screenshot_folder(const std::filesystem::path& configured)
    {
        if (!configured.empty())
        {
            return configured;
        }
        const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        const QString base = pictures.isEmpty() ? QDir::homePath() + QStringLiteral("/Pictures") : pictures;
        return std::filesystem::path{ base.toStdWString() } / "Avis";
    }

    std::filesystem::path unique_screenshot_path(
        const std::filesystem::path& folder, const QString& name, const std::set<std::filesystem::path>& taken)
    {
        const std::filesystem::path first = folder / name.toStdWString();
        const auto free = [&taken](const std::filesystem::path& path)
        {
            std::error_code error;
            return !taken.contains(path) && !std::filesystem::exists(path, error);
        };
        if (free(first))
        {
            return first;
        }
        const std::wstring stem = first.stem().wstring();
        const std::wstring extension = first.extension().wstring();
        for (int suffix = 2;; ++suffix)
        {
            std::filesystem::path candidate = folder / (stem + L"-" + std::to_wstring(suffix) + extension);
            if (free(candidate))
            {
                return candidate;
            }
        }
    }

    screenshot_controller::screenshot_controller(
        configuration::screenshot_settings settings, dependencies dependencies, QObject* const parent) :
        QObject(parent),
        settings_{ std::move(settings) },
        dependencies_{ std::move(dependencies) }
    {}

    screenshot_controller::~screenshot_controller()
    {
        stdexec::sync_wait(writes_.on_empty());
    }

    void screenshot_controller::set_window(QQuickWindow* const window)
    {
        window_ = window;
    }

    QVariantList screenshot_controller::presets()
    {
        QVariantList list;
        const auto add = [&list](const int width, const int height, const QString& label)
        { list.append(QVariantMap{ { "width", width }, { "height", height }, { "label", label } }); };
        add(1920, 1080, QStringLiteral("1920 × 1080 (Full HD)"));
        add(2560, 1440, QStringLiteral("2560 × 1440 (QHD)"));
        add(3840, 2160, QStringLiteral("3840 × 2160 (4K)"));
        add(7680, 4320, QStringLiteral("7680 × 4320 (8K)"));
        return list;
    }

    QString screenshot_controller::folder() const
    {
        return path_text(screenshot_folder(settings_.folder));
    }

    void screenshot_controller::set_include_debug_view(const bool include)
    {
        if (include == settings_.include_debug_view)
        {
            return;
        }
        settings_.include_debug_view = include;
        if (dependencies_.save)
        {
            dependencies_.save(settings_);
        }
        Q_EMIT settings_changed();
    }

    std::filesystem::path
        screenshot_controller::next_path(const rendering::screenshot_metadata& metadata, const kind what)
    {
        const std::filesystem::path folder = screenshot_folder(settings_.folder);
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        if (error)
        {
            report(what, {}, io::make_error(error, "creating the screenshot folder", folder));
            return {};
        }
        std::filesystem::path path = unique_screenshot_path(
            folder,
            screenshot_file_name(metadata.scenario, metadata.step, QDateTime::currentDateTime()),
            pending_paths_);
        pending_paths_.insert(path);
        return path;
    }

    void screenshot_controller::request(rendering::screenshot_request request, const kind what)
    {
        if (!dependencies_.request)
        {
            report(what, {}, make_error(generic_error_kind::logic_error, "the renderer isn't running"));
            return;
        }
        request.metadata = dependencies_.metadata ? dependencies_.metadata(false) : rendering::screenshot_metadata{};
        request.path = next_path(request.metadata, what);
        if (request.path.empty())
        {
            return;
        }
        request.id = next_id_++;
        const std::uint64_t id = request.id;
        const std::filesystem::path path = request.path;
        requested_.emplace(id, what);
        if (!dependencies_.request(std::move(request)))
        {
            requested_.erase(id);
            report(what, path, make_error(generic_error_kind::logic_error, "the renderer isn't running"));
        }
    }

    void screenshot_controller::captureViewport()
    {
        request(
            rendering::screenshot_request{ .mode = rendering::screenshot_mode::viewport,
                                           .include_debug_blit = settings_.include_debug_view },
            kind::viewport);
    }

    void screenshot_controller::captureCustom(const int width, const int height, const bool include_debug_view)
    {
        if (width <= 0 || height <= 0 || width > maximum_width() || height > maximum_height())
        {
            report(
                kind::custom,
                {},
                make_error(
                    generic_error_kind::invalid_configuration,
                    std::format(
                        "{} x {} is outside 1 x 1 to {} x {}", width, height, maximum_width(), maximum_height())));
            return;
        }
        const configuration::screenshot_settings::size size{ .width = static_cast<std::uint32_t>(width),
                                                             .height = static_cast<std::uint32_t>(height) };
        if (size != settings_.custom || include_debug_view != settings_.include_debug_view)
        {
            settings_.custom = size;
            settings_.include_debug_view = include_debug_view;
            if (dependencies_.save)
            {
                dependencies_.save(settings_);
            }
            Q_EMIT settings_changed();
        }
        request(
            rendering::screenshot_request{ .mode = rendering::screenshot_mode::custom,
                                           .width = size.width,
                                           .height = size.height,
                                           .include_debug_blit = include_debug_view },
            kind::custom);
    }

    void screenshot_controller::captureWindow()
    {
        if (window_ == nullptr)
        {
            report(kind::window, {}, make_error(generic_error_kind::logic_error, "there is no window to capture"));
            return;
        }
        // On the GUI thread: the window as Qt shows it, the viewport with the frame it displays (12 §6.3)
        QImage image = window_->grabWindow();
        if (image.isNull())
        {
            report(kind::window, {}, make_error(generic_error_kind::logic_error, "the window could not be grabbed"));
            return;
        }
        image = image.convertToFormat(QImage::Format_RGBA8888);

        const rendering::screenshot_metadata metadata =
            dependencies_.metadata ? dependencies_.metadata(true) : rendering::screenshot_metadata{};
        const std::filesystem::path path = next_path(metadata, kind::window);
        if (path.empty())
        {
            return;
        }

        const auto width = static_cast<std::uint32_t>(image.width());
        const auto height = static_cast<std::uint32_t>(image.height());
        const auto row_pitch = static_cast<std::uint32_t>(image.bytesPerLine());
        std::vector<std::byte> pixels(static_cast<std::size_t>(image.sizeInBytes()));
        std::memcpy(pixels.data(), image.constBits(), pixels.size());

        // Reported back on the GUI thread; dropped if the controller is gone (its destructor waits for the scope)
        const auto finish = [this, path](std::optional<error> failure) noexcept
        {
            QMetaObject::invokeMethod(
                this,
                [this, path, failure = std::move(failure)]() { report(kind::window, path, failure); },
                Qt::QueuedConnection);
        };

        auto work =
            stdexec::schedule(stdexec::get_parallel_scheduler()) |
            stdexec::then(
                [pixels = std::move(pixels), width, height, row_pitch, text = rendering::screenshot_text(metadata)]()
                {
                    auto png = rendering::encode_png(width, height, pixels, row_pitch, text);
                    if (!png)
                    {
                        throw avis::runtime_error{ std::move(png).error() };
                    }
                    return std::move(*png);
                }) |
            stdexec::let_value([path](std::vector<std::byte>& png)
                               { return io::write_file(path, std::move(png), io::write_policy::atomic_replace); }) |
            stdexec::then([finish]() noexcept { finish(std::nullopt); }) |
            stdexec::upon_error([finish]<typename Error>(Error&& failure) noexcept
                                { finish(threading::detail::to_internal_error(std::forward<Error>(failure))); }) |
            stdexec::upon_stopped(
                [finish]() noexcept
                { finish(make_error(generic_error_kind::cancelled, "the screenshot's write was stopped")); });
        writes_.spawn(std::move(work));
    }

    void screenshot_controller::add_results(const std::vector<rendering::screenshot_result>& results)
    {
        for (const rendering::screenshot_result& result : results)
        {
            const auto found = requested_.find(result.id);
            if (found == requested_.end())
            {
                continue; // not this controller's
            }
            const kind what = found->second;
            requested_.erase(found);
            report(what, result.path, result.failure);
        }
    }

    void screenshot_controller::report(
        const kind what, const std::filesystem::path& path, const std::optional<error>& failure)
    {
        pending_paths_.erase(path);
        const QString title = kind_text(what == kind::custom, what == kind::window);
        const auto log = log::get("ui");
        if (failure)
        {
            log->error("{} failed: {}", title.toStdString(), std::format("{}", *failure));
            Q_EMIT toast_requested(
                QStringLiteral("%1 failed: %2").arg(title, QString::fromStdString(failure->message)), QString{}, true);
            return;
        }
        log->info("{} saved: {}", title.toStdString(), path.string());
        Q_EMIT toast_requested(
            QStringLiteral("%1 saved: %2").arg(title, path_text(path.filename())), path_text(path), false);
    }

    void screenshot_controller::openFile(const QString& path) const
    {
        if (path.isEmpty() || !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
        {
            log::get("ui")->warn("the screenshot {} could not be opened", path.toStdString());
        }
    }

    void screenshot_controller::showInFolder(const QString& path) const
    {
        // Explorer opens the folder with the file selected
        if (path.isEmpty() ||
            !QProcess::startDetached(
                QStringLiteral("explorer.exe"), { QStringLiteral("/select,"), QDir::toNativeSeparators(path) }))
        {
            log::get("ui")->warn("the folder of {} could not be shown", path.toStdString());
        }
    }
} // namespace avis::visualizer::ui
