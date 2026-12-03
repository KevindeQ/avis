#ifndef AVIS_WORKBENCH_UI_TIMELINE_MODEL_H
#define AVIS_WORKBENCH_UI_TIMELINE_MODEL_H

// The timeline strip under the viewport (docs/design/12-workbench.md §11.4): the run history's markers, a row each in
// step order, with their kind, source and colour, a lane per source (the World, then the hosts as they appear, the
// Workbench's own last), the run's last step and the current one, and which kinds pause the run.
//
// activate() is a click on a marker: it shows what happened (`details`), and asks for its entity to be selected and
// the log filtered to its step (marker_activated, which workbench_root carries out).
//
// It reads the run_history it's given, which the owner changes and then reports: appended() after markers were added
// at the end, reset() after anything else. GUI thread only.

#include "simulation/run_history.h"

#include <QAbstractListModel>
#include <QColor>
#include <QString>
#include <QStringList>

#include <cstddef>

namespace avis::workbench::ui
{
    class timeline_model final : public QAbstractListModel
    {
        Q_OBJECT
        // The last committed step, -1 before the first: the strip's extent
        Q_PROPERTY(qint64 lastStep READ last_step NOTIFY range_changed)
        // The step on screen, -1 without a run
        Q_PROPERTY(qint64 currentStep READ current_step NOTIFY current_changed)
        // The lanes, top to bottom
        Q_PROPERTY(QStringList sources READ sources NOTIFY range_changed)
        // The marker kinds that pause the run (Simulation → Pause On)
        Q_PROPERTY(QStringList pauseOn READ pause_on NOTIFY pause_on_changed)
        // What the last clicked marker says; empty until one is
        Q_PROPERTY(QString details READ details NOTIFY details_changed)
        Q_PROPERTY(int count READ count NOTIFY range_changed)

    public:
        enum role
        {
            kind_role = Qt::UserRole + 1, // "contact_start", …
            step_role,
            time_role, // "12.34 s"
            source_role, // "world", "host-a", "workbench"
            lane_role, // the source's index in `sources`
            name_role, // a model event's name, a contact's type, a privileged request
            message_role,
            entity_role, // the decimal id (ui/entity_key.h), empty for none
            color_role,
            pauses_role, // its kind is in pauseOn
            summary_role, // the tooltip: "contact_start at step 42 (8.40 s), host-a: …"
        };

        // `history` outlives the model
        explicit timeline_model(const simulation::run_history& history, QObject* parent = nullptr);

        // The history changed: `count` markers were added at its end, or anything (a new run, a marker inside)
        void appended(std::size_t count);
        void reset();

        void set_current_step(qint64 step);
        void set_pause_on(const QStringList& kinds);

        // A click on the marker of `row`
        Q_INVOKABLE void activate(int row);

        // The kind's colour on the strip (one per kind; the lane gives the source)
        static QColor color_of(avis::simulation::marker_kind kind);

        qint64 last_step() const noexcept;

        qint64 current_step() const noexcept
        {
            return current_step_;
        }

        QStringList sources() const
        {
            return sources_;
        }

        QStringList pause_on() const
        {
            return pause_on_;
        }

        QString details() const
        {
            return details_;
        }

        int count() const noexcept
        {
            return static_cast<int>(history_.markers().size());
        }

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void range_changed();
        void current_changed();
        void pause_on_changed();
        void details_changed();
        // A marker was clicked: select its entity (0 for none) and filter the log to its step
        void marker_activated(qint64 step, quint64 entity);

    private:
        // The lanes for the markers from `first` on
        void add_sources(std::size_t first);
        QString summary(const simulation::history_marker& marker) const;

        const simulation::run_history& history_;
        std::size_t rows_ = 0; // the markers the view knows
        QStringList sources_;
        QStringList pause_on_;
        qint64 current_step_ = -1;
        QString details_;
    };
} // namespace avis::workbench::ui

#endif
