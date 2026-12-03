#ifndef AVIS_WORKBENCH_UI_LOG_MODEL_H
#define AVIS_WORKBENCH_UI_LOG_MODEL_H

// The Log panel's records (docs/design/12-workbench.md §6, 13 §7: the UI ring-buffer sink):
// - log_sink is an spdlog sink, added to every logger with avis::log::add_output. It keeps what was logged on any
//   thread until the GUI thread takes it, and wakes the model once per batch.
// - log_model is the ring of the last `capacity` records (10,000), oldest first: a full ring drops its oldest rows as
//   new ones arrive.
// - log_filter_model filters it by level, logger and text for the panel.
//
// Faults (error and critical) are flagged for highlighting. The World's and hosts' records (02 §5.12) join through
// append(), tagged by their source and step (12.22): the timeline's markers filter the panel to a step across sources.

#include "simulation/remote_logs.h"

#include "avis/log.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QSortFilterProxyModel>
#include <QString>
#include <QStringList>
#include <spdlog/sinks/base_sink.h>

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

namespace avis::workbench::ui
{
    struct log_record
    {
        QDateTime time;
        log_level level = log_level::info;
        QString logger;
        QString thread; // the thread's name, or its id
        QString message;
        QString source; // empty for the Workbench's own, else "world" or the host's id
        qint64 step = -1; // the simulation step it was logged in; -1 for none

        // Highlighted in the panel
        bool fault() const noexcept
        {
            return level == log_level::error || level == log_level::critical;
        }
    };

    // A World's or host's record as the panel shows it
    log_record to_log_record(const simulation::remote_log& log);

    class log_sink final : public spdlog::sinks::base_sink<std::mutex>
    {
    public:
        // Keeps at most `capacity` records between two takes; older ones are dropped
        explicit log_sink(std::size_t capacity);

        // Called, under the sink's lock and on the logging thread, when the first record after a take arrives. Must
        // not block or log. Null: nobody is woken.
        void set_wake(std::function<void()> wake);

        // The records since the last call, oldest first
        std::vector<log_record> take();

    protected:
        void sink_it_(const spdlog::details::log_msg& message) override;
        void flush_() override {}

    private:
        std::size_t capacity_;
        std::deque<log_record> pending_;
        std::function<void()> wake_;
    };

    class log_model final : public QAbstractListModel
    {
        Q_OBJECT
        // Every logger seen so far, sorted, for the panel's logger filter
        Q_PROPERTY(QStringList loggers READ loggers NOTIFY loggers_changed)
        Q_PROPERTY(int count READ count NOTIFY count_changed)

    public:
        enum role
        {
            time_role = Qt::UserRole + 1, // "hh:mm:ss.zzz", local time
            level_role, // avis::log_level as an int
            level_name_role, // "info", "warn", …
            logger_role,
            thread_role,
            message_role,
            fault_role, // error or critical
            source_role, // "" for the Workbench's own, else "world" or the host's id
            step_role, // the simulation step, -1 for none
        };

        static constexpr std::size_t default_capacity = 10'000;

        explicit log_model(std::size_t capacity = default_capacity, QObject* parent = nullptr);
        ~log_model() override; // removes the sink from the loggers

        // The sink feeding this model. Added to the loggers with avis::log::add_output by install().
        const std::shared_ptr<log_sink>& sink() const noexcept
        {
            return sink_;
        }

        // Adds the sink to every logger; logs (to the other outputs) when that fails
        void install();

        // Appends records, oldest first, dropping the ring's oldest rows past the capacity
        void append(std::vector<log_record> records);

        // Takes what the sink holds (queued from the sink's wake)
        void take_from_sink();

        std::size_t capacity() const noexcept
        {
            return capacity_;
        }

        int count() const noexcept
        {
            return static_cast<int>(records_.size());
        }

        QStringList loggers() const;

        // The record of a row, for tests and the panel's copy
        const log_record& record(int row) const
        {
            return records_.at(static_cast<std::size_t>(row));
        }

        Q_INVOKABLE void clear();

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void loggers_changed();
        void count_changed();

    private:
        std::size_t capacity_;
        std::deque<log_record> records_;
        std::set<QString> loggers_;
        std::shared_ptr<log_sink> sink_;
        bool installed_ = false;
    };

    // The panel's filters over a log_model. An empty logger or text filter lets everything through.
    class log_filter_model final : public QSortFilterProxyModel
    {
        Q_OBJECT
        // The lowest avis::log_level shown
        Q_PROPERTY(int minimumLevel READ minimum_level WRITE set_minimum_level NOTIFY filter_changed)
        // One logger's records only
        Q_PROPERTY(QString logger READ logger WRITE set_logger NOTIFY filter_changed)
        // Records whose message contains it, ignoring case
        Q_PROPERTY(QString text READ text WRITE set_text NOTIFY filter_changed)
        // The records of one simulation step, from every source (a timeline marker's); -1 for every record
        Q_PROPERTY(qint64 step READ step WRITE set_step NOTIFY filter_changed)

    public:
        explicit log_filter_model(QObject* parent = nullptr);

        int minimum_level() const noexcept
        {
            return minimum_level_;
        }

        void set_minimum_level(int level);

        const QString& logger() const noexcept
        {
            return logger_;
        }

        void set_logger(const QString& logger);

        const QString& text() const noexcept
        {
            return text_;
        }

        void set_text(const QString& text);

        qint64 step() const noexcept
        {
            return step_;
        }

        void set_step(qint64 step);

    Q_SIGNALS:
        void filter_changed();

    protected:
        bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override;

    private:
        int minimum_level_ = static_cast<int>(log_level::trace);
        QString logger_;
        QString text_;
        qint64 step_ = -1;
    };
} // namespace avis::workbench::ui

#endif
