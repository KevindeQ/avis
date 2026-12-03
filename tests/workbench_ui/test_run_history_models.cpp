// 12.22: ui::timeline_model and ui::signal_plot_model over a run history, and the log filter a marker click sets

#include "simulation/remote_logs.h"
#include "simulation/run_history.h"
#include "ui/log_model.h"
#include "ui/signal_plot_model.h"
#include "ui/timeline_model.h"
#include "ui_tests.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace
{
    namespace simulation = avis::workbench::simulation;
    using avis::simulation::marker_kind;
    using avis::workbench::ui::log_filter_model;
    using avis::workbench::ui::log_model;
    using avis::workbench::ui::signal_plot_model;
    using avis::workbench::ui::timeline_model;

    simulation::history_marker marker(
        const marker_kind kind,
        const avis::simulation::step_index step,
        std::string source,
        const avis::network::protocol::entity_id entity = avis::network::protocol::no_entity)
    {
        return { .marker = { .kind = kind, .message = "what happened", .step = step },
                 .source = std::move(source),
                 .entity = entity };
    }

    simulation::remote_log log_at(std::string source, const std::uint64_t step, std::string message)
    {
        return { .source = std::move(source), .record = { .message = std::move(message), .step_index = step } };
    }

    class run_history_models_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void timeline_rows_follow_the_history()
        {
            simulation::run_history history;
            history.clear(std::chrono::milliseconds{ 100 });
            timeline_model timeline{ history };
            QAbstractItemModelTester tester{ &timeline, QAbstractItemModelTester::FailureReportingMode::QtTest };

            history.append({ .step = 0 });
            timeline.appended(0);
            QCOMPARE(timeline.rowCount(), 0);
            QCOMPARE(timeline.last_step(), qint64{ 0 });

            const simulation::history_step step{
                .step = 12,
                .markers = { marker(marker_kind::contact_start, 12, "world", 7),
                             marker(marker_kind::warning, 12, "host-a") },
            };
            history.append(step);
            timeline.appended(step.markers.size());
            QCOMPARE(timeline.rowCount(), 2);
            QCOMPARE(timeline.last_step(), qint64{ 12 });
            QCOMPARE(timeline.sources(), (QStringList{ "world", "host-a" }));

            const QModelIndex first = timeline.index(0);
            QCOMPARE(first.data(timeline_model::kind_role).toString(), QStringLiteral("contact_start"));
            QCOMPARE(first.data(timeline_model::time_role).toString(), QStringLiteral("1.20 s"));
            QCOMPARE(first.data(timeline_model::lane_role).toInt(), 0);
            QCOMPARE(first.data(timeline_model::entity_role).toString(), QStringLiteral("7"));
            QCOMPARE(timeline.index(1).data(timeline_model::lane_role).toInt(), 1);
            QCOMPARE(timeline.index(1).data(timeline_model::entity_role).toString(), QString{});

            // The Workbench's own lane stays last; a host seen later goes before it
            history.append({ .step = 13, .markers = { marker(marker_kind::long_step, 13, "workbench") } });
            timeline.appended(1);
            history.append({ .step = 14, .markers = { marker(marker_kind::model_event, 14, "host-b") } });
            timeline.appended(1);
            QCOMPARE(timeline.sources(), (QStringList{ "world", "host-a", "host-b", "workbench" }));
            QCOMPARE(timeline.index(2).data(timeline_model::lane_role).toInt(), 3);

            // The pause-on kinds are flagged
            timeline.set_pause_on({ "contact_start" });
            QVERIFY(first.data(timeline_model::pauses_role).toBool());
            QVERIFY(!timeline.index(1).data(timeline_model::pauses_role).toBool());

            // A new run
            history.clear();
            timeline.reset();
            QCOMPARE(timeline.rowCount(), 0);
            QCOMPARE(timeline.last_step(), qint64{ -1 });
            QVERIFY(timeline.sources().isEmpty());
        }

        // The task's test: clicking a marker filters the log model to its step, across sources
        void clicking_a_marker_filters_the_log_to_its_step()
        {
            simulation::run_history history;
            timeline_model timeline{ history };
            log_model log;
            log_filter_model filter;
            filter.setSourceModel(&log);
            QObject::connect(
                &timeline,
                &timeline_model::marker_activated,
                &filter,
                [&](const qint64 step, quint64) { filter.set_step(step); });

            log.append(
                { avis::workbench::ui::to_log_record(log_at("world", 3, "world at 3")),
                  avis::workbench::ui::to_log_record(log_at("host-a", 3, "host at 3")),
                  avis::workbench::ui::to_log_record(log_at("host-a", 4, "host at 4")),
                  { .message = "the Workbench's own" } });
            QCOMPARE(filter.rowCount(), 4);
            QCOMPARE(log.index(1).data(log_model::source_role).toString(), QStringLiteral("host-a"));
            QCOMPARE(log.index(3).data(log_model::step_role).toLongLong(), qint64{ -1 });

            history.append({ .step = 3, .markers = { marker(marker_kind::contact_start, 3, "host-a", 9) } });
            timeline.appended(1);

            QSignalSpy activated{ &timeline, &timeline_model::marker_activated };
            timeline.activate(0);
            QCOMPARE(activated.size(), 1);
            QCOMPARE(activated.front().at(0).toLongLong(), qint64{ 3 });
            QCOMPARE(activated.front().at(1).toULongLong(), quint64{ 9 });
            QVERIFY(timeline.details().startsWith(QStringLiteral("contact_start at step 3")));

            QCOMPARE(filter.rowCount(), 2);
            QCOMPARE(filter.index(0, 0).data(log_model::message_role).toString(), QStringLiteral("world at 3"));
            QCOMPARE(filter.index(1, 0).data(log_model::message_role).toString(), QStringLiteral("host at 3"));

            filter.set_step(-1);
            QCOMPARE(filter.rowCount(), 4);

            // A row that isn't there does nothing
            timeline.activate(5);
            QCOMPARE(activated.size(), 1);
        }

        void plots_draw_and_inspect_the_history()
        {
            simulation::run_history history;
            history.clear(std::chrono::milliseconds{ 100 });
            signal_plot_model plots{ history };

            // The scenario's plots open at start, before their signals have values
            plots.started({ { "host-a/control.steering" } });
            QCOMPARE(plots.plot_count(), 1);
            QCOMPARE(plots.plotSignals(0), (QStringList{ "host-a/control.steering" }));

            QSignalSpy names_changed{ &plots, &signal_plot_model::signals_changed };
            for (avis::simulation::step_index k = 0; k <= 1000; ++k)
            {
                simulation::history_step step{ .step = k };
                step.samples.push_back(
                    { .signal = "host-a/control.steering",
                      .value = k == 500 ? 10.0 : 0.0,
                      .unit = "rad",
                      .entity = 21,
                      .key = "control.steering" });
                if (k == 500)
                {
                    step.markers.push_back(marker(marker_kind::contact_start, 500, "host-a"));
                }
                history.append(step);
            }
            plots.appended();
            QCOMPARE(names_changed.size(), 1);
            QCOMPARE(plots.signal_names(), (QStringList{ "host-a/control.steering" }));
            QCOMPARE(plots.duration(), 100.0);

            // At 100 px: at most two points per pixel, and the spike at step 500 survives
            const QVariantMap series = plots.series(0, 100);
            QCOMPARE(series.value("maximum").toDouble(), 10.0);
            QCOMPARE(series.value("minimum").toDouble(), 0.0);
            const QVariantList curves = series.value("curves").toList();
            QCOMPARE(curves.size(), 1);
            const QVariantMap curve = curves.front().toMap();
            QCOMPARE(curve.value("unit").toString(), QStringLiteral("rad"));
            const QVariantList points = curve.value("points").toList();
            QVERIFY(points.size() <= 2 * 2 * 100);
            bool spike = false;
            for (qsizetype i = 0; i + 1 < points.size(); i += 2)
            {
                spike = spike || points[i + 1].toDouble() == 10.0;
            }
            QVERIFY(spike);

            // A click: the value at the step and its marker, rounded to the nearest step
            const QString text = plots.inspect(0, 50.02);
            QVERIFY2(text.startsWith(QStringLiteral("step 500 (50.00 s)")), qPrintable(text));
            QVERIFY2(text.contains(QStringLiteral("host-a/control.steering = 10 rad")), qPrintable(text));
            QVERIFY2(text.contains(QStringLiteral("marker contact_start (host-a)")), qPrintable(text));

            // The inspector's Plot button: a new plot of the property's signal, the tab asked for
            QSignalSpy requested{ &plots, &signal_plot_model::plot_requested };
            QVERIFY(plots.plotProperty(QStringLiteral("21"), QStringLiteral("control.steering")));
            QCOMPARE(requested.size(), 1);
            QCOMPARE(plots.plot_count(), 2);
            QVERIFY(!plots.plotProperty(QStringLiteral("21"), QStringLiteral("control.throttle")));
            QCOMPARE(plots.plot_count(), 2);

            // Editing
            plots.addSignal(1, QStringLiteral("timing.world.compose"));
            plots.addSignal(1, QStringLiteral("timing.world.compose"));
            QCOMPARE(plots.plotSignals(1).size(), 2);
            plots.removeSignal(1, QStringLiteral("host-a/control.steering"));
            QCOMPARE(plots.plotSignals(1), (QStringList{ "timing.world.compose" }));
            plots.removePlot(0);
            QCOMPARE(plots.plot_count(), 1);

            // A run without plots of its own keeps the ones open
            plots.started({});
            QCOMPARE(plots.plot_count(), 1);
        }
    };
} // namespace

std::unique_ptr<QObject> avis::workbench_ui_tests::make_run_history_models_test()
{
    return std::make_unique<run_history_models_test>();
}

#include "test_run_history_models.moc"
