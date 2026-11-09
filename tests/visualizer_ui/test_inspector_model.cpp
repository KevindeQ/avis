// 12.14: ui::inspector_model, the selected entity's rows

#include "ui/inspector_model.h"
#include "ui_tests.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>

#include <chrono>
#include <memory>
#include <optional>

namespace
{
    namespace scene = avis::scene;
    using namespace std::chrono_literals;
    using avis::visualizer::ui::format_field;
    using avis::visualizer::ui::format_update;
    using avis::visualizer::ui::inspector_model;

    scene::reflected_entity car(const double speed)
    {
        scene::reflected_entity entity;
        entity.id = 7;
        entity.name = "car";
        entity.components = {
            { .name = "vehicle",
              .fields = { { .name = "speed", .unit = "m/s", .value = speed }, { .name = "primary", .value = true } } },
            { .name = "transform",
              .fields = { { .name = "position", .unit = "m", .value = Eigen::Vector3d{ 1.0, 2.0, 3.0 } } } },
            // Shown as the updates section instead, relative to the time
            { .name = "update_stamp", .fields = { { .name = "created_step", .value = std::uint64_t{ 10 } } } },
        };
        entity.properties = {
            { .key = "perception.class", .value = std::string{ "car" } },
            { .key = "perception.confidence", .value = 0.5 },
            { .key = "lane", .value = std::int64_t{ 2 } },
        };
        entity.stamp.created = { .step = 10, .time = 1s };
        entity.stamp.pose = scene::components::update_time{ .step = 1234, .time = 3s };
        entity.world_bounds = scene::aabb{ .minimum = { 0.0f, 0.0f, 0.0f }, .maximum = { 4.0f, 2.0f, 1.5f } };
        entity.world_position = Eigen::Vector3f{ 2.0f, 1.0f, 0.0f };
        return entity;
    }

    // The row named `name` under `parent`
    QModelIndex child(const QAbstractItemModel& model, const QString& name, const QModelIndex& parent = {})
    {
        for (int row = 0; row < model.rowCount(parent); ++row)
        {
            const QModelIndex index = model.index(row, 0, parent);
            if (index.data(inspector_model::name_role).toString() == name)
            {
                return index;
            }
        }
        return {};
    }

    QString value(const QModelIndex& index)
    {
        return index.data(inspector_model::value_role).toString();
    }

    class inspector_model_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void formats_values_and_stamps()
        {
            QCOMPARE(
                format_update(scene::components::update_time{ .step = 1234, .time = 3000ms }, 4200ms),
                QString{ "1.2 s ago (step 1234)" });
            QCOMPARE(format_update(std::nullopt, 4200ms), QString{ "never" });
            QCOMPARE(
                format_update(scene::components::update_time{ .step = 5, .time = 5s }, 4s),
                QString{ "0.0 s ago (step 5)" });

            QCOMPARE(format_field(true), QString{ "true" });
            QCOMPARE(format_field(std::int64_t{ -3 }), QString{ "-3" });
            QCOMPARE(format_field(12.3456), QString{ "12.346" });
            QCOMPARE(format_field(Eigen::Vector3d{ 1.0, 2.5, -3.0 }), QString{ "(1.000, 2.500, -3.000)" });
            QCOMPARE(format_field(std::string{ "text" }), QString{ "text" });
        }

        void shows_the_entity()
        {
            inspector_model model;
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };
            QSignalSpy entity{ &model, &inspector_model::entity_changed };
            model.set_time(4200ms);
            model.set_entity(car(10.0));
            QCOMPARE(entity.count(), 1);
            QVERIFY(model.has_entity());
            QCOMPARE(model.entity_name(), QString{ "car" });

            // updates, the two components (not update_stamp), properties, bounds
            QCOMPARE(model.rowCount(), 5);
            QVERIFY(!child(model, "update_stamp").isValid());
            const QModelIndex updates = child(model, "updates");
            QCOMPARE(value(child(model, "pose", updates)), QString{ "1.2 s ago (step 1234)" });
            QCOMPARE(value(child(model, "created", updates)), QString{ "3.2 s ago (step 10)" });
            QCOMPARE(value(child(model, "geometry", updates)), QString{ "never" });
            QCOMPARE(value(child(model, "latest", updates)), QString{ "1.2 s ago (step 1234)" });

            const QModelIndex speed = child(model, "speed", child(model, "vehicle"));
            QCOMPARE(value(speed), QString{ "10.000" });
            QCOMPARE(speed.data(inspector_model::unit_role).toString(), QString{ "m/s" });

            // Dotted keys group the properties
            const QModelIndex properties = child(model, "properties");
            QCOMPARE(model.rowCount(properties), 2); // perception, lane
            const QModelIndex perception = child(model, "perception", properties);
            QVERIFY(perception.data(inspector_model::group_role).toBool());
            QCOMPARE(value(child(model, "class", perception)), QString{ "car" });
            QCOMPARE(value(child(model, "lane", properties)), QString{ "2" });

            const QModelIndex bounds = child(model, "bounds");
            QCOMPARE(value(child(model, "size", bounds)), QString{ "(4.000, 2.000, 1.500)" });
            QCOMPARE(value(child(model, "position", bounds)), QString{ "(2.000, 1.000, 0.000)" });

            // Cleared
            model.set_entity(std::nullopt);
            QVERIFY(!model.has_entity());
            QCOMPARE(model.rowCount(), 0);
        }

        void updates_keep_the_rows()
        {
            inspector_model model;
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };
            model.set_time(4s);
            model.set_entity(car(10.0));

            const QPersistentModelIndex speed = child(model, "speed", child(model, "vehicle"));
            const QPersistentModelIndex confidence =
                child(model, "confidence", child(model, "perception", child(model, "properties")));
            const QPersistentModelIndex pose = child(model, "pose", child(model, "updates"));
            QSignalSpy reset{ &model, &QAbstractItemModel::modelReset };
            QSignalSpy changed{ &model, &QAbstractItemModel::dataChanged };
            QSignalSpy inserted{ &model, &QAbstractItemModel::rowsInserted };
            QSignalSpy removed{ &model, &QAbstractItemModel::rowsRemoved };

            // New values: the same rows, one dataChanged each
            model.set_entity(car(12.5));
            QCOMPARE(reset.count(), 0);
            QVERIFY(speed.isValid());
            QCOMPARE(value(speed), QString{ "12.500" });
            QCOMPARE(changed.count(), 1);
            QCOMPARE(changed.first().at(0).value<QModelIndex>(), QModelIndex{ speed });

            // A property comes and one goes: rows inserted and removed, the others kept
            scene::reflected_entity next = car(12.5);
            next.properties.erase(next.properties.begin()); // perception.class
            next.properties.push_back({ .key = "perception.speed", .value = 3.0, .unit = "m/s" });
            next.properties.push_back({ .key = "tracking.age", .value = std::int64_t{ 4 } });
            model.set_entity(next);
            QCOMPARE(reset.count(), 0);
            QVERIFY(confidence.isValid());
            QCOMPARE(value(confidence), QString{ "0.500" });
            QCOMPARE(removed.count(), 1); // perception.class
            QCOMPARE(inserted.count(), 2); // perception.speed, the tracking group
            const QModelIndex properties = child(model, "properties");
            QCOMPARE(value(child(model, "age", child(model, "tracking", properties))), QString{ "4" });

            // The stamps follow the time, in place
            changed.clear();
            model.set_time(5s);
            QCOMPARE(value(pose), QString{ "2.0 s ago (step 1234)" });
            QCOMPARE(changed.count(), 3); // created, pose and latest; the two others are "never"
            QCOMPARE(reset.count(), 0);

            // Another entity starts afresh
            scene::reflected_entity other = car(1.0);
            other.id = 8;
            model.set_entity(other);
            QCOMPARE(reset.count(), 1);
            QVERIFY(!speed.isValid());
        }
    };
} // namespace

std::unique_ptr<QObject> avis::visualizer_ui_tests::make_inspector_model_test()
{
    return std::make_unique<inspector_model_test>();
}

#include "test_inspector_model.moc"
