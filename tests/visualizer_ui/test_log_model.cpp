// 12.13: ui::log_model, log_filter_model and log_sink, the Log panel's records

#include "ui/log_model.h"
#include "ui_tests.h"

#include "avis/log.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>
#include <spdlog/details/log_msg.h>

#include <memory>
#include <string>
#include <vector>

namespace
{
    using avis::log_level;
    using avis::visualizer::ui::log_filter_model;
    using avis::visualizer::ui::log_model;
    using avis::visualizer::ui::log_record;
    using avis::visualizer::ui::log_sink;

    log_record record(const QString& message, const log_level level = log_level::info, const QString& logger = "ui")
    {
        return {
            .time = QDateTime::currentDateTime(), .level = level, .logger = logger, .thread = "test", .message = message
        };
    }

    std::vector<log_record> numbered(const int first, const int count)
    {
        std::vector<log_record> records;
        for (int index = first; index < first + count; ++index)
        {
            records.push_back(record(QString::number(index)));
        }
        return records;
    }

    QString message_at(const QAbstractItemModel& model, const int row)
    {
        return model.index(row, 0).data(log_model::message_role).toString();
    }

    class log_model_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void the_ring_drops_the_oldest_records()
        {
            log_model model{ 100 };
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };
            QSignalSpy removed{ &model, &QAbstractItemModel::rowsRemoved };

            model.append(numbered(0, 60));
            QCOMPARE(model.rowCount(), 60);
            QCOMPARE(removed.count(), 0);

            // 60 + 70 = 130: the 30 oldest go
            model.append(numbered(60, 70));
            QCOMPARE(model.rowCount(), 100);
            QCOMPARE(removed.count(), 1);
            QCOMPARE(message_at(model, 0), QString{ "30" });
            QCOMPARE(message_at(model, 99), QString{ "129" });

            // A batch larger than the ring keeps only its newest records
            model.append(numbered(1000, 250));
            QCOMPARE(model.rowCount(), 100);
            QCOMPARE(message_at(model, 0), QString{ "1150" });
            QCOMPARE(message_at(model, 99), QString{ "1249" });

            model.clear();
            QCOMPARE(model.rowCount(), 0);
            QCOMPARE(model.count(), 0);
        }

        void the_default_capacity_is_10000()
        {
            log_model model;
            QCOMPARE(model.capacity(), std::size_t{ 10'000 });
            for (int batch = 0; batch < 12; ++batch)
            {
                model.append(numbered(batch * 1000, 1000));
            }
            QCOMPARE(model.rowCount(), 10'000);
            QCOMPARE(message_at(model, 0), QString{ "2000" });
        }

        void roles_and_loggers()
        {
            log_model model;
            QSignalSpy loggers{ &model, &log_model::loggers_changed };
            model.append(
                { record("fine", log_level::info, "scene"),
                  record("broken", log_level::error, "rhi"),
                  record("worse", log_level::critical, "rhi") });

            QCOMPARE(model.loggers(), (QStringList{ "rhi", "scene" }));
            QCOMPARE(loggers.count(), 1);
            model.append({ record("again", log_level::warn, "scene") });
            QCOMPARE(loggers.count(), 1); // no new logger

            const QModelIndex first = model.index(0, 0);
            QCOMPARE(first.data(log_model::logger_role).toString(), QString{ "scene" });
            QCOMPARE(first.data(log_model::level_name_role).toString(), QString{ "info" });
            QCOMPARE(first.data(log_model::level_role).toInt(), static_cast<int>(log_level::info));
            QCOMPARE(first.data(log_model::fault_role).toBool(), false);
            QCOMPARE(first.data(log_model::time_role).toString().size(), qsizetype{ 12 }); // hh:mm:ss.zzz
            QCOMPARE(model.index(1, 0).data(log_model::fault_role).toBool(), true);
            QCOMPARE(model.index(2, 0).data(log_model::fault_role).toBool(), true);
            QCOMPARE(model.index(3, 0).data(log_model::fault_role).toBool(), false); // a warning isn't a fault
            QVERIFY(model.roleNames().values().contains("levelName"));
        }

        void the_filters()
        {
            log_model model{ 1000 };
            log_filter_model filter;
            filter.setSourceModel(&model);
            QAbstractItemModelTester tester{ &filter, QAbstractItemModelTester::FailureReportingMode::QtTest };

            model.append(
                { record("Device created", log_level::info, "rhi"),
                  record("frame took long", log_level::warn, "render"),
                  record("device removed", log_level::error, "rhi"),
                  record("tick", log_level::debug, "simulation") });
            QCOMPARE(filter.rowCount(), 4);

            filter.set_minimum_level(static_cast<int>(log_level::warn));
            QCOMPARE(filter.rowCount(), 2);

            filter.set_logger("rhi");
            QCOMPARE(filter.rowCount(), 1);
            QCOMPARE(message_at(filter, 0), QString{ "device removed" });

            filter.set_minimum_level(static_cast<int>(log_level::trace));
            filter.set_text("DEVICE"); // ignores case
            QCOMPARE(filter.rowCount(), 2);

            filter.set_logger({});
            filter.set_text("took");
            QCOMPARE(filter.rowCount(), 1);
            QCOMPARE(message_at(filter, 0), QString{ "frame took long" });

            // New records are filtered as they arrive, and dropped ones leave the proxy too
            model.append({ record("took again", log_level::info, "render") });
            QCOMPARE(filter.rowCount(), 2);
            filter.set_text({});
            QCOMPARE(filter.rowCount(), 5);
            model.append(numbered(0, 1000)); // pushes every earlier record out
            QCOMPARE(filter.rowCount(), 1000);
            filter.set_text("took");
            QCOMPARE(filter.rowCount(), 0);
        }

        void the_sink_feeds_the_model()
        {
            log_model model{ 100 };
            const std::shared_ptr<log_sink> sink = model.sink();
            QSignalSpy inserted{ &model, &QAbstractItemModel::rowsInserted };

            // Logged on this thread, as any logger would: the model takes them from the event loop, in one batch
            avis::log::set_thread_name("ui-test");
            for (int index = 0; index < 5; ++index)
            {
                const std::string text = "message " + std::to_string(index);
                sink->log(spdlog::details::log_msg{ "scene", spdlog::level::warn, text });
            }
            QCOMPARE(model.rowCount(), 0);
            QTRY_COMPARE(model.rowCount(), 5);
            QCOMPARE(inserted.count(), 1);
            QCOMPARE(model.record(0).logger, QString{ "scene" });
            QCOMPARE(model.record(0).level, log_level::warn);
            QCOMPARE(model.record(0).thread, QString{ "ui-test" });
            QCOMPARE(model.record(4).message, QString{ "message 4" });

            // The sink keeps at most the ring's size between two takes
            for (int index = 0; index < 150; ++index)
            {
                sink->log(spdlog::details::log_msg{ "core", spdlog::level::info, "flood" });
            }
            QCOMPARE(sink->take().size(), std::size_t{ 100 });
            QCoreApplication::processEvents(); // the queued take finds nothing
            QCOMPARE(model.rowCount(), 5);
            avis::log::set_thread_name({});
        }
    };
} // namespace

std::unique_ptr<QObject> avis::visualizer_ui_tests::make_log_model_test()
{
    return std::make_unique<log_model_test>();
}

#include "test_log_model.moc"
