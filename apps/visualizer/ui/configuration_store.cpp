#include "ui/configuration_store.h"

#include "avis/log.h"

#include <format>
#include <utility>

namespace avis::visualizer::ui
{
    configuration_store::configuration_store(
        configuration::visualizer_configuration configuration,
        std::filesystem::path path,
        const std::chrono::milliseconds delay,
        writer write,
        QObject* const parent) :
        QObject(parent),
        configuration_{ std::move(configuration) },
        path_{ std::move(path) },
        write_{ write ? std::move(write) : writer{ &configuration::save_visualizer_configuration } }
    {
        timer_.setSingleShot(true);
        timer_.setInterval(delay);
        QObject::connect(&timer_, &QTimer::timeout, this, [this]() { flush(); });
    }

    configuration_store::~configuration_store()
    {
        flush();
    }

    void configuration_store::update(const std::function<void(configuration::visualizer_configuration&)>& change)
    {
        configuration::visualizer_configuration changed = configuration_;
        change(changed);
        if (changed == configuration_)
        {
            return;
        }
        const bool recent_changed = changed.ui.recent_files != configuration_.ui.recent_files;
        configuration_ = std::move(changed);
        pending_ = true;
        timer_.start();
        if (recent_changed)
        {
            Q_EMIT recent_files_changed();
        }
    }

    bool configuration_store::flush()
    {
        timer_.stop();
        if (!pending_)
        {
            return true;
        }
        if (path_.empty())
        {
            pending_ = false;
            return true;
        }
        if (const result<void> written = write_(configuration_, path_); !written)
        {
            if (!failing_)
            {
                log::get("ui")->error(
                    "the settings could not be saved to {}: {}", path_.string(), std::format("{}", written.error()));
                failing_ = true;
            }
            return false;
        }
        if (failing_)
        {
            log::get("ui")->info("the settings were saved to {} again", path_.string());
            failing_ = false;
        }
        pending_ = false;
        return true;
    }

    void configuration_store::add_recent_file(const std::filesystem::path& file)
    {
        update([&](configuration::visualizer_configuration& configuration)
               { configuration::add_recent_file(configuration.ui, file); });
    }

    void configuration_store::set_last_driver(const std::string& driver_id)
    {
        update([&](configuration::visualizer_configuration& configuration)
               { configuration.ui.last_driver = driver_id; });
    }

    QStringList configuration_store::recent_files() const
    {
        QStringList files;
        for (const std::filesystem::path& file : configuration_.ui.recent_files)
        {
            files.push_back(QString::fromStdWString(file.wstring()));
        }
        return files;
    }

    void configuration_store::clearRecentFiles()
    {
        update([](configuration::visualizer_configuration& configuration) { configuration.ui.recent_files.clear(); });
    }
} // namespace avis::visualizer::ui
