#include "ui/log_model.h"

#include <QMetaObject>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <string>
#include <utility>

namespace avis::workbench::ui
{
    namespace
    {
        log_level from_spdlog(const spdlog::level::level_enum level) noexcept
        {
            switch (level)
            {
            case spdlog::level::trace:
                return log_level::trace;
            case spdlog::level::debug:
                return log_level::debug;
            case spdlog::level::info:
                return log_level::info;
            case spdlog::level::warn:
                return log_level::warn;
            case spdlog::level::err:
                return log_level::error;
            case spdlog::level::critical:
                return log_level::critical;
            default:
                return log_level::off;
            }
        }

        QString level_name(const log_level level)
        {
            switch (level)
            {
            case log_level::trace:
                return QStringLiteral("trace");
            case log_level::debug:
                return QStringLiteral("debug");
            case log_level::info:
                return QStringLiteral("info");
            case log_level::warn:
                return QStringLiteral("warn");
            case log_level::error:
                return QStringLiteral("error");
            case log_level::critical:
                return QStringLiteral("critical");
            case log_level::off:
                break;
            }
            return QStringLiteral("off");
        }

        QString text_of(const spdlog::string_view_t text)
        {
            return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        }
    } // namespace

    log_record to_log_record(const simulation::remote_log& log)
    {
        // The protocol's levels are avis::log_level's without `off`, in the same order (02 §5.12)
        const auto level =
            static_cast<log_level>(std::min(static_cast<int>(log.record.level), static_cast<int>(log_level::critical)));
        return {
            .time = QDateTime::fromMSecsSinceEpoch(log.record.timestamp_ns / 1'000'000),
            .level = level,
            .logger = QString::fromStdString(log.record.logger),
            .message = QString::fromStdString(log.record.message),
            .source = QString::fromStdString(log.source),
            .step = log.record.has_step() ? static_cast<qint64>(log.record.step_index) : -1,
        };
    }

    // ---- log_sink ----

    log_sink::log_sink(const std::size_t capacity) : capacity_{ capacity } {}

    void log_sink::set_wake(std::function<void()> wake)
    {
        const std::lock_guard lock{ mutex_ };
        wake_ = std::move(wake);
    }

    std::vector<log_record> log_sink::take()
    {
        const std::lock_guard lock{ mutex_ };
        std::vector<log_record> taken{ std::make_move_iterator(pending_.begin()),
                                       std::make_move_iterator(pending_.end()) };
        pending_.clear();
        return taken;
    }

    void log_sink::sink_it_(const spdlog::details::log_msg& message)
    {
        // The thread that logs is the one named, as in the file's [t:…] field
        const std::string_view name = log::thread_name();
        log_record record{
            .time = QDateTime::fromMSecsSinceEpoch(
                std::chrono::duration_cast<std::chrono::milliseconds>(message.time.time_since_epoch()).count()),
            .level = from_spdlog(message.level),
            .logger = text_of(message.logger_name),
            .thread = name.empty() ? QString::number(message.thread_id) :
                                     QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())),
            .message = text_of(message.payload),
        };

        const bool first = pending_.empty();
        pending_.push_back(std::move(record));
        if (pending_.size() > capacity_)
        {
            pending_.pop_front();
        }
        if (first && wake_)
        {
            wake_();
        }
    }

    // ---- log_model ----

    log_model::log_model(const std::size_t capacity, QObject* const parent) :
        QAbstractListModel(parent),
        capacity_{ capacity > 0 ? capacity : 1 },
        sink_{ std::make_shared<log_sink>(capacity_) }
    {
        // A queued call to a model that's gone is dropped by Qt; the sink loses its wake before that anyway
        sink_->set_wake([this]()
                        { QMetaObject::invokeMethod(this, [this]() { take_from_sink(); }, Qt::QueuedConnection); });
    }

    log_model::~log_model()
    {
        sink_->set_wake({});
        if (installed_)
        {
            log::remove_output(sink_);
        }
    }

    void log_model::install()
    {
        if (installed_)
        {
            return;
        }
        if (const result<void> added = log::add_output(sink_); !added)
        {
            log::get("ui")->warn("the Log panel won't show the log: {}", added.error().message);
            return;
        }
        installed_ = true;
    }

    void log_model::take_from_sink()
    {
        append(sink_->take());
    }

    void log_model::append(std::vector<log_record> records)
    {
        if (records.empty())
        {
            return;
        }
        if (records.size() > capacity_)
        {
            records.erase(records.begin(), records.end() - static_cast<std::ptrdiff_t>(capacity_));
        }

        // The oldest rows go first, so the ring never holds more than its capacity
        const std::size_t total = records_.size() + records.size();
        if (total > capacity_)
        {
            const std::size_t dropped = total - capacity_;
            beginRemoveRows({}, 0, static_cast<int>(dropped) - 1);
            records_.erase(records_.begin(), records_.begin() + static_cast<std::ptrdiff_t>(dropped));
            endRemoveRows();
        }

        bool new_logger = false;
        const int first = static_cast<int>(records_.size());
        beginInsertRows({}, first, first + static_cast<int>(records.size()) - 1);
        for (log_record& record : records)
        {
            new_logger = loggers_.insert(record.logger).second || new_logger;
            records_.push_back(std::move(record));
        }
        endInsertRows();

        if (new_logger)
        {
            Q_EMIT loggers_changed();
        }
        Q_EMIT count_changed();
    }

    QStringList log_model::loggers() const
    {
        return QStringList{ loggers_.begin(), loggers_.end() };
    }

    void log_model::clear()
    {
        if (records_.empty())
        {
            return;
        }
        beginResetModel();
        records_.clear();
        endResetModel();
        Q_EMIT count_changed();
    }

    int log_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : static_cast<int>(records_.size());
    }

    QVariant log_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        {
            return {};
        }
        const log_record& record = records_[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
        case message_role:
            return record.message;
        case time_role:
            return record.time.toLocalTime().toString(QStringLiteral("hh:mm:ss.zzz"));
        case level_role:
            return static_cast<int>(record.level);
        case level_name_role:
            return level_name(record.level);
        case logger_role:
            return record.logger;
        case thread_role:
            return record.thread;
        case fault_role:
            return record.fault();
        case source_role:
            return record.source;
        case step_role:
            return record.step;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> log_model::roleNames() const
    {
        return {
            { time_role, "time" },     { level_role, "level" },   { level_name_role, "levelName" },
            { logger_role, "logger" }, { thread_role, "thread" }, { message_role, "message" },
            { fault_role, "fault" },   { source_role, "source" }, { step_role, "step" },
        };
    }

    // ---- log_filter_model ----

    log_filter_model::log_filter_model(QObject* const parent) : QSortFilterProxyModel(parent) {}

    void log_filter_model::set_minimum_level(const int level)
    {
        if (level == minimum_level_)
        {
            return;
        }
        beginFilterChange();
        minimum_level_ = level;
        endFilterChange(Direction::Rows);
        Q_EMIT filter_changed();
    }

    void log_filter_model::set_logger(const QString& logger)
    {
        if (logger == logger_)
        {
            return;
        }
        beginFilterChange();
        logger_ = logger;
        endFilterChange(Direction::Rows);
        Q_EMIT filter_changed();
    }

    void log_filter_model::set_text(const QString& text)
    {
        if (text == text_)
        {
            return;
        }
        beginFilterChange();
        text_ = text;
        endFilterChange(Direction::Rows);
        Q_EMIT filter_changed();
    }

    void log_filter_model::set_step(const qint64 step)
    {
        const qint64 next = std::max<qint64>(step, -1);
        if (next == step_)
        {
            return;
        }
        beginFilterChange();
        step_ = next;
        endFilterChange(Direction::Rows);
        Q_EMIT filter_changed();
    }

    bool log_filter_model::filterAcceptsRow(const int source_row, const QModelIndex& source_parent) const
    {
        const QModelIndex index = sourceModel()->index(source_row, 0, source_parent);
        if (index.data(log_model::level_role).toInt() < minimum_level_)
        {
            return false;
        }
        if (step_ >= 0 && index.data(log_model::step_role).toLongLong() != step_)
        {
            return false;
        }
        if (!logger_.isEmpty() && index.data(log_model::logger_role).toString() != logger_)
        {
            return false;
        }
        return text_.isEmpty() || index.data(log_model::message_role).toString().contains(text_, Qt::CaseInsensitive);
    }
} // namespace avis::workbench::ui
