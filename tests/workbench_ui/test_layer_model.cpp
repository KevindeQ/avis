// 12.23: ui::layer_model, the debug layers' toggles

#include "ui/layer_model.h"
#include "ui_tests.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>

#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace
{
    namespace simulation = avis::workbench::simulation;
    using avis::workbench::ui::layer_model;

    using strings = std::vector<std::string>;

    class layer_model_test final : public QObject
    {
        Q_OBJECT

    private:
        // The rows as "<depth> <kind> <name> <on|off|some>"
        static QStringList rows(const layer_model& model)
        {
            QStringList text;
            for (int row = 0; row < model.rowCount(); ++row)
            {
                const QModelIndex at = model.index(row);
                const QString state = at.data(layer_model::checked_role).toBool() ? QStringLiteral("on") :
                                      at.data(layer_model::partial_role).toBool() ? QStringLiteral("some") :
                                                                                    QStringLiteral("off");
                text.append(QStringLiteral("%1 %2 %3 %4")
                                .arg(at.data(layer_model::depth_role).toInt())
                                .arg(
                                    at.data(layer_model::kind_role).toString(),
                                    at.data(layer_model::name_role).toString(),
                                    state));
            }
            return text;
        }

        static int row_of(const layer_model& model, const QString& host, const QString& path)
        {
            for (int row = 0; row < model.rowCount(); ++row)
            {
                const QModelIndex at = model.index(row);
                if (at.data(layer_model::host_role).toString() == host &&
                    at.data(layer_model::path_role).toString() == path)
                {
                    return row;
                }
            }
            return -1;
        }

    private Q_SLOTS:
        void toggles_group_by_prefix()
        {
            layer_model model{ {} };
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };
            QCOMPARE(model.count(), 0);

            model.started({ { .host = "host-a", .layers = { "planner/corridor" } }, { .host = "host-b" } });
            model.known(
                { .host = "host-a",
                  .layers = { "planner/candidates", "perception/clusters", "planner", "planner-old" } });

            // In name order, a group's layers under it; "planner" is a layer and a group
            QCOMPARE(
                rows(model),
                (QStringList{ "0 host host-a some",
                              "1 objects ideal objects off",
                              "1 group perception off",
                              "2 layer clusters off",
                              "1 layer planner some",
                              "2 layer candidates off",
                              "2 layer corridor on",
                              "1 layer planner-old off",
                              "0 host host-b off",
                              "1 objects ideal objects off" }));
            QCOMPARE(model.index(5).data(layer_model::path_role).toString(), QStringLiteral("planner/candidates"));
            QCOMPARE(model.index(0).data(layer_model::path_role).toString(), QString{});
            QCOMPARE(model.enabled("host-a"), strings{ "planner/corridor" });
            QCOMPARE(
                model.disabled("host-a"),
                (strings{ "perception/clusters", "planner", "planner-old", "planner/candidates" }));

            // A new run starts over
            model.started({ { .host = "host-c" } });
            QCOMPARE(rows(model), (QStringList{ "0 host host-c off", "1 objects ideal objects off" }));
        }

        // The task's test: off hides and sends the rest at once
        void turning_a_layer_off_sends_the_remaining_set()
        {
            std::vector<simulation::simulation_command> posted;
            layer_model model{ [&](simulation::simulation_command command) { posted.push_back(std::move(command)); } };
            model.started(
                { { .host = "host-a",
                    .layers = { "planner/corridor", "planner/candidates", "perception/clusters" } } });

            model.setChecked(row_of(model, "host-a", "planner/corridor"), false);
            QCOMPARE(posted.size(), std::size_t{ 1 });
            const auto* sent = std::get_if<simulation::set_debug_layers>(&posted.back());
            QVERIFY(sent != nullptr);
            QCOMPARE(sent->host, std::string{ "host-a" });
            QCOMPARE(sent->enabled, (strings{ "perception/clusters", "planner/candidates" }));
            QCOMPARE(sent->hidden, strings{ "planner/corridor" });
            QVERIFY(model.index(row_of(model, "host-a", "planner")).data(layer_model::partial_role).toBool());

            // A group turns all its layers off, then on
            model.setChecked(row_of(model, "host-a", "planner"), false);
            sent = std::get_if<simulation::set_debug_layers>(&posted.back());
            QCOMPARE(sent->enabled, strings{ "perception/clusters" });
            QCOMPARE(sent->hidden, (strings{ "planner/candidates", "planner/corridor" }));
            model.setChecked(row_of(model, "host-a", "planner"), true);
            sent = std::get_if<simulation::set_debug_layers>(&posted.back());
            QCOMPARE(sent->enabled.size(), std::size_t{ 3 });
            QVERIFY(sent->hidden.empty());

            // The host's row: everything
            model.setChecked(row_of(model, "host-a", ""), false);
            sent = std::get_if<simulation::set_debug_layers>(&posted.back());
            QVERIFY(sent->enabled.empty());
            QCOMPARE(sent->hidden.size(), std::size_t{ 3 });

            // A row that isn't there
            model.setChecked(99, true);
            QCOMPARE(posted.size(), std::size_t{ 4 });

            // The ideal objects: the Workbench's own toggle, not a layer
            model.setChecked(1, true);
            QCOMPARE(posted.size(), std::size_t{ 5 });
            const auto* objects = std::get_if<simulation::set_objects_shown>(&posted.back());
            QVERIFY(objects != nullptr);
            QCOMPARE(objects->host, std::string{ "host-a" });
            QVERIFY(objects->shown);
            QVERIFY(model.index(1).data(layer_model::checked_role).toBool());
            QVERIFY(!model.index(0).data(layer_model::checked_role).toBool()); // the layers are still off
            QVERIFY(model.enabled("host-a").empty());
        }

        void a_new_layer_from_the_stream_appears()
        {
            layer_model model{ {} };
            model.started({ { .host = "host-a", .layers = { "planner/corridor" } } });
            QSignalSpy count_changed{ &model, &layer_model::count_changed };
            QSignalSpy reset{ &model, &QAbstractItemModel::modelReset };

            model.known({ .host = "host-a", .layers = { "planner/lookahead" } });
            QCOMPARE(model.count(), 5);
            QCOMPARE(count_changed.size(), 1);
            const int row = row_of(model, "host-a", "planner/lookahead");
            QVERIFY(row > 0);
            QVERIFY(!model.index(row).data(layer_model::checked_role).toBool()); // known, not turned on

            // Known again: nothing changes
            model.known({ .host = "host-a", .layers = { "planner/lookahead", "planner/corridor" } });
            QCOMPARE(reset.size(), 1);

            // A host seen first in the stream goes last
            model.known({ .host = "host-b", .layers = { "x" } });
            QCOMPARE(rows(model).last(), QStringLiteral("1 layer x off"));
        }
    };
} // namespace

std::unique_ptr<QObject> avis::workbench_ui_tests::make_layer_model_test()
{
    return std::make_unique<layer_model_test>();
}

#include "test_layer_model.moc"
