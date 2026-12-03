#include "ui/timeline_model.h"

#include "ui/entity_key.h"

#include <chrono>

namespace avis::workbench::ui
{
    namespace
    {
        QString text_of(const std::string_view text)
        {
            return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        }

        QString time_text(const avis::simulation::step_index step, const avis::simulation::simulation_duration delta)
        {
            const double seconds = std::chrono::duration<double>(avis::simulation::time_of_step(step, delta)).count();
            return QStringLiteral("%1 s").arg(seconds, 0, 'f', 2);
        }
    } // namespace

    timeline_model::timeline_model(const simulation::run_history& history, QObject* const parent) :
        QAbstractListModel(parent),
        history_{ history }
    {
        rows_ = history_.markers().size();
        add_sources(0);
    }

    void timeline_model::appended(const std::size_t count)
    {
        const std::size_t total = history_.markers().size();
        if (count == 0 || rows_ + count != total)
        {
            if (rows_ != total)
            {
                reset();
                return;
            }
            Q_EMIT range_changed(); // the last step moved
            return;
        }
        beginInsertRows({}, static_cast<int>(rows_), static_cast<int>(total - 1));
        const std::size_t first = rows_;
        const qsizetype lanes = sources_.size();
        rows_ = total;
        add_sources(first);
        endInsertRows();
        if (sources_.size() != lanes && first > 0)
        {
            // A source inserted before the Workbench's lane moves that lane down
            Q_EMIT dataChanged(index(0), index(static_cast<int>(first) - 1), { lane_role });
        }
        Q_EMIT range_changed();
    }

    void timeline_model::reset()
    {
        beginResetModel();
        rows_ = history_.markers().size();
        sources_.clear();
        add_sources(0);
        endResetModel();
        if (history_.markers().empty() && !details_.isEmpty())
        {
            details_.clear();
            Q_EMIT details_changed();
        }
        Q_EMIT range_changed();
    }

    void timeline_model::set_current_step(const qint64 step)
    {
        if (step != current_step_)
        {
            current_step_ = step;
            Q_EMIT current_changed();
        }
    }

    void timeline_model::set_pause_on(const QStringList& kinds)
    {
        if (kinds == pause_on_)
        {
            return;
        }
        pause_on_ = kinds;
        Q_EMIT pause_on_changed();
        if (rows_ > 0)
        {
            Q_EMIT dataChanged(index(0), index(static_cast<int>(rows_) - 1), { pauses_role });
        }
    }

    void timeline_model::activate(const int row)
    {
        if (row < 0 || static_cast<std::size_t>(row) >= rows_)
        {
            return;
        }
        const simulation::history_marker& marker = history_.markers()[static_cast<std::size_t>(row)];
        details_ = summary(marker);
        Q_EMIT details_changed();
        Q_EMIT marker_activated(static_cast<qint64>(marker.marker.step), static_cast<quint64>(marker.entity));
    }

    QColor timeline_model::color_of(const avis::simulation::marker_kind kind)
    {
        using avis::simulation::marker_kind;
        switch (kind)
        {
        case marker_kind::contact_start:
        case marker_kind::contact_end:
            return QColor{ 0xf8, 0x51, 0x49 }; // red
        case marker_kind::left_drivable:
        case marker_kind::entered_drivable:
            return QColor{ 0xd2, 0x99, 0x22 }; // amber
        case marker_kind::no_ground:
            return QColor{ 0xa3, 0x71, 0xf7 }; // violet
        case marker_kind::host_fault:
            return QColor{ 0xff, 0x00, 0x66 }; // magenta
        case marker_kind::warning:
            return QColor{ 0xe3, 0xb3, 0x41 }; // yellow
        case marker_kind::sensor_degraded:
        case marker_kind::sensor_no_data:
            return QColor{ 0x58, 0xa6, 0xff }; // blue
        case marker_kind::privileged_use:
            return QColor{ 0x8b, 0x94, 0x9e }; // grey
        case marker_kind::model_event:
            return QColor{ 0x3f, 0xb9, 0x50 }; // green
        case marker_kind::long_step:
            return QColor{ 0xdb, 0x6d, 0x28 }; // orange
        }
        return QColor{ 0x8b, 0x94, 0x9e };
    }

    qint64 timeline_model::last_step() const noexcept
    {
        const auto last = history_.last_step();
        return last ? static_cast<qint64>(*last) : -1;
    }

    int timeline_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : static_cast<int>(rows_);
    }

    QVariant timeline_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        {
            return {};
        }
        const simulation::history_marker& marker = history_.markers()[static_cast<std::size_t>(index.row())];
        const QString kind = text_of(avis::simulation::to_string(marker.marker.kind));
        switch (role)
        {
        case Qt::DisplayRole:
        case kind_role:
            return kind;
        case step_role:
            return static_cast<qint64>(marker.marker.step);
        case time_role:
            return time_text(marker.marker.step, history_.delta_time());
        case source_role:
            return QString::fromStdString(marker.source);
        case lane_role:
            return static_cast<int>(sources_.indexOf(QString::fromStdString(marker.source)));
        case name_role:
            return QString::fromStdString(marker.marker.name);
        case message_role:
            return QString::fromStdString(marker.marker.message);
        case entity_role:
            return marker.entity != network::protocol::no_entity ? entity_key(marker.entity) : QString{};
        case color_role:
            return color_of(marker.marker.kind);
        case pauses_role:
            return pause_on_.contains(kind);
        case summary_role:
            return summary(marker);
        default:
            return {};
        }
    }

    QHash<int, QByteArray> timeline_model::roleNames() const
    {
        return {
            { kind_role, "kind" },       { step_role, "step" },       { time_role, "time" },
            { source_role, "source" },   { lane_role, "lane" },       { name_role, "name" },
            { message_role, "message" }, { entity_role, "entity" },   { color_role, "markerColor" },
            { pauses_role, "pauses" },   { summary_role, "summary" },
        };
    }

    void timeline_model::add_sources(const std::size_t first)
    {
        // The World first, the hosts as they appear, the Workbench's own last
        const QString world = QStringLiteral("world");
        const QString workbench = QStringLiteral("workbench");
        for (std::size_t index = first; index < rows_; ++index)
        {
            const QString source = QString::fromStdString(history_.markers()[index].source);
            if (sources_.contains(source))
            {
                continue;
            }
            if (source == world)
            {
                sources_.prepend(source);
            }
            else if (source == workbench || !sources_.contains(workbench))
            {
                sources_.append(source);
            }
            else
            {
                sources_.insert(sources_.indexOf(workbench), source);
            }
        }
    }

    QString timeline_model::summary(const simulation::history_marker& marker) const
    {
        QString text = QStringLiteral("%1 at step %2 (%3)")
                           .arg(text_of(avis::simulation::to_string(marker.marker.kind)))
                           .arg(marker.marker.step)
                           .arg(time_text(marker.marker.step, history_.delta_time()));
        if (!marker.source.empty())
        {
            text += QStringLiteral(", %1").arg(QString::fromStdString(marker.source));
        }
        if (!marker.marker.name.empty())
        {
            text += QStringLiteral(" [%1]").arg(QString::fromStdString(marker.marker.name));
        }
        if (!marker.marker.message.empty())
        {
            text += QStringLiteral(": %1").arg(QString::fromStdString(marker.marker.message));
        }
        return text;
    }
} // namespace avis::workbench::ui
