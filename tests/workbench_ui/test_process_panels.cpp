// 12.26: the World panel and the host panels (ui::process_panels and its models)

#include "simulation/connection_thread.h"
#include "ui/layer_model.h"
#include "ui/process_panels.h"
#include "ui_tests.h"

#include <QAbstractItemModelTester>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QTest>

#include <memory>
#include <numbers>
#include <string>
#include <variant>
#include <vector>

namespace
{
    namespace sim = avis::simulation;
    namespace wsim = avis::workbench::simulation;
    namespace protocol = avis::network::protocol;
    using avis::workbench::ui::panel_row;
    using avis::workbench::ui::panel_section;
    using avis::workbench::ui::process_panels;

    const panel_section* section_of(const std::vector<panel_section>& sections, const QString& title)
    {
        for (const panel_section& section : sections)
        {
            if (section.title == title)
            {
                return &section;
            }
        }
        return nullptr;
    }

    const panel_row* row_of(const panel_section* section, const QString& label)
    {
        if (section == nullptr)
        {
            return nullptr;
        }
        for (const panel_row& row : section->rows)
        {
            if (row.label == label)
            {
                return &row;
            }
        }
        return nullptr;
    }

    QString value_of(const std::vector<panel_section>& sections, const QString& title, const QString& label)
    {
        const panel_row* row = row_of(section_of(sections, title), label);
        return row != nullptr ? row->value : QStringLiteral("<none>");
    }

    sim::run_files two_hosts()
    {
        sim::run_files run;
        sim::host_setup a;
        a.name = "a";
        a.model = { .name = "lane_follower", .parameters = "target_speed: 8.0\npid:\n  kp: 0.5\n" };
        a.privileged.world_geometry = false;
        a.actuation_delay = 2;
        a.sensors.push_back({ .name = "roof", .kind = sim::sensor_kind::lidar, .model = "vlp16" });
        run.hosts.push_back({ .id = "host-a" });
        run.hosts.back().setup.parsed.value = a;
        run.hosts.push_back({ .id = "host-b" });
        run.hosts.back().setup.parsed.value = sim::host_setup{ .name = "b" };
        return run;
    }

    wsim::connection_state bound_state()
    {
        wsim::connection_state state;
        state.scenario_hosts = { "host-a", "host-b" };
        wsim::bound_world world;
        world.zenoh_id = "z1";
        world.description.world_id = "local-world";
        world.description.world_version = "1.2";
        world.description.protocol_major = 1;
        world.description.debug_mode = { .enabled = true, .lease_ms = 3000 };
        world.description.gpu.adapter_name = "Test GPU";
        world.description.gpu.features = protocol::world::required_gpu_features;
        world.description.worlds.push_back(
            { .world_id = "town", .name = "Town", .routes = { "r1" }, .spawns = { "s1", "s2" } });
        state.world = world;
        wsim::bound_host host;
        host.slot = "host-a";
        host.description.host_id = "driver-1";
        host.description.build_id = "abc123";
        state.hosts.push_back(host);
        return state;
    }

    wsim::run_details details()
    {
        wsim::run_details out;
        out.world = protocol::world::load_reply{};
        out.world->run_frame.anchor_cell = 0x1234;
        out.world->run_frame.origin_wgs84 = { 48.1, 11.5, 520.0 };
        out.world->step_count = 600;
        out.host_ids = { "host-a", "host-b" };
        protocol::host::load_reply a;
        a.effective_parameters = "target_speed: 8.0\npid: {kp: 0.5, ki: 0.0}\n";
        a.privileged = { "ideal_objects" };
        a.sensors.push_back(
            { .name = "roof",
              .sensor_id = 7,
              .key = "avis/s/host-a/sensor/7",
              .kind = protocol::world_host::sensor_kind::lidar,
              .model = "vlp16",
              .effective_parameters = "beams: 16" });
        out.hosts = { a, std::nullopt };
        return out;
    }

    class process_panels_test final : public QObject
    {
        Q_OBJECT

    private:
        std::vector<wsim::simulation_command> posted_;

        auto post()
        {
            return [this](wsim::simulation_command command) { posted_.push_back(std::move(command)); };
        }

    private Q_SLOTS:
        void init()
        {
            posted_.clear();
        }

        void world_panel()
        {
            wsim::run_history history;
            avis::workbench::ui::layer_model layers{ post() };
            process_panels panels{ history, layers, post() };

            QVERIFY(!panels.world_panel().bound());
            QCOMPARE(value_of(panels.world_panel().section_list(), "Connection", "state"), QStringLiteral("not bound"));

            panels.set_connections(bound_state());
            const auto& sections = panels.world_panel().section_list();
            QVERIFY(panels.world_panel().bound());
            QCOMPARE(panels.world_panel().title(), QStringLiteral("World — local-world"));
            QCOMPARE(value_of(sections, "Connection", "debug mode"), QStringLiteral("on (lease 3000 ms)"));
            QCOMPARE(value_of(sections, "Worlds", "town"), QStringLiteral("Town · 1 routes, 2 spawns"));
            QCOMPARE(value_of(sections, "GPU", "adapter"), QStringLiteral("Test GPU"));
            QVERIFY(!row_of(section_of(sections, "GPU"), "features")->marked); // every feature there
            QVERIFY(section_of(sections, "Run frame") == nullptr);

            panels.set_run_details(details());
            QCOMPARE(
                value_of(panels.world_panel().section_list(), "Run frame", "anchor cell"),
                QStringLiteral("0x0000000000001234"));
            QCOMPARE(value_of(panels.world_panel().section_list(), "Run frame", "steps"), QStringLiteral("600"));

            // Tiles and prefetch lead the telemetry
            protocol::telemetry telemetry;
            telemetry.counters = { { .name = "memory.rss_mib", .value = 812.0 },
                                   { .name = "prefetch.queued", .value = 3.0 },
                                   { .name = "tiles.resident", .value = 42.0 } };
            panels.add_telemetry({ { .source = "world", .telemetry = telemetry } });
            panels.rebuild();
            const panel_section* counters = section_of(panels.world_panel().section_list(), "Telemetry");
            QVERIFY(counters != nullptr);
            QCOMPARE(counters->rows.size(), std::size_t{ 3 });
            QCOMPARE(counters->rows[0].label, QStringLiteral("tiles.resident"));
            QCOMPARE(counters->rows[1].label, QStringLiteral("prefetch.queued"));
            QCOMPARE(counters->rows[2].value, QStringLiteral("812"));

            // The last step's timings and the stream, from the history
            history.append(
                { .step = 0,
                  .samples = { { .signal = "timing.world.compose", .value = 1.5, .unit = "ms" },
                               { .signal = "stream.world.messages", .value = 10.0 } } });
            history.append(
                { .step = 1,
                  .samples = { { .signal = "timing.world.compose", .value = 2.25, .unit = "ms" },
                               { .signal = "timing.world.contacts", .value = 0.5, .unit = "ms" },
                               { .signal = "timing.host-a.advance", .value = 4.0, .unit = "ms" },
                               { .signal = "stream.world.messages", .value = 20.0 } } });
            panels.step_appended();
            QTRY_VERIFY(section_of(panels.world_panel().section_list(), "Step 1 timings (ms)") != nullptr);
            const auto& after = panels.world_panel().section_list();
            QCOMPARE(value_of(after, "Step 1 timings (ms)", "compose"), QStringLiteral("2.25"));
            QCOMPARE(value_of(after, "Step 1 timings (ms)", "total"), QStringLiteral("2.75"));
            QCOMPARE(row_of(section_of(after, "Step 1 timings (ms)"), "advance"), nullptr); // the host's
            QCOMPARE(value_of(after, "Scene stream (messages per step)", "world"), QStringLiteral("20 (avg 15.0)"));

            panels.run_started();
            QVERIFY(section_of(panels.world_panel().section_list(), "Telemetry") == nullptr);
            QVERIFY(section_of(panels.world_panel().section_list(), "Run frame") == nullptr);
        }

        void host_panels()
        {
            wsim::run_history history;
            avis::workbench::ui::layer_model layers{ post() };
            process_panels panels{ history, layers, post() };
            QAbstractItemModelTester tester{ &panels.host_panels(),
                                             QAbstractItemModelTester::FailureReportingMode::QtTest };

            panels.set_run(two_hosts());
            QCOMPARE(panels.host_panels().count(), 2);
            const auto& a = panels.host_panels().panels()[0];
            QCOMPARE(a.host, QStringLiteral("host-a"));
            QVERIFY(!a.bound);
            QCOMPARE(value_of(a.sections, "Connection", "state"), QStringLiteral("not bound"));
            // Before a load: the setup's model, parameters and sensors
            QCOMPARE(value_of(a.sections, "Model", "name"), QStringLiteral("lane_follower"));
            QCOMPARE(value_of(a.sections, "Model", "pid.kp"), QStringLiteral("0.5"));
            QCOMPARE(value_of(a.sections, "Sensors", "roof"), QStringLiteral("lidar"));
            QCOMPARE(value_of(a.sections, "Privileged requests", "world_geometry"), QStringLiteral("off"));
            QCOMPARE(value_of(a.sections, "Actuation", "delay"), QStringLiteral("2 steps"));
            const auto& b = panels.host_panels().panels()[1];
            QVERIFY(section_of(b.sections, "Actuation") == nullptr); // a delay of 0 isn't shown
            QVERIFY(section_of(b.sections, "Privileged requests") == nullptr);

            panels.set_connections(bound_state());
            QCOMPARE(panels.host_panels().count(), 2); // the same hosts: rows kept
            QVERIFY(panels.host_panels().panels()[0].bound);
            QVERIFY(!panels.host_panels().panels()[1].bound);
            QCOMPARE(
                value_of(panels.host_panels().panels()[0].sections, "Connection", "build_id"),
                QStringLiteral("abc123"));
            QCOMPARE(
                panels.host_panels().data(
                    panels.host_panels().index(0), avis::workbench::ui::host_panels_model::bound_role),
                QVariant{ true });

            // After a load: the effective parameters, the loaded sensors, the privileged requests used (marked)
            panels.set_run_details(details());
            const auto& loaded = panels.host_panels().panels()[0].sections;
            QCOMPARE(value_of(loaded, "Model", "pid.ki"), QStringLiteral("0.0"));
            QCOMPARE(value_of(loaded, "Sensor roof", "key"), QStringLiteral("avis/s/host-a/sensor/7"));
            QCOMPARE(value_of(loaded, "Sensor roof", "beams"), QStringLiteral("16"));
            const panel_row* lidar = row_of(section_of(loaded, "Sensor roof"), "lidar");
            QVERIFY(lidar != nullptr);
            QCOMPARE(lidar->sensor, QStringLiteral("roof"));
            QVERIFY(!lidar->shown);
            const panel_row* used = row_of(section_of(loaded, "Privileged requests"), "ideal_objects");
            QVERIFY(used != nullptr && used->marked);
            QCOMPARE(value_of(loaded, "Privileged requests", "world_geometry"), QStringLiteral("off"));

            // The host's timings only
            history.append(
                { .step = 0,
                  .samples = { { .signal = "timing.host-a.advance", .value = 4.0, .unit = "ms" },
                               { .signal = "timing.world.compose", .value = 1.0, .unit = "ms" } } });
            panels.rebuild();
            const auto& timed = panels.host_panels().panels()[0].sections;
            QCOMPARE(value_of(timed, "Step 0 timings (ms)", "advance"), QStringLiteral("4.00"));
            QCOMPARE(row_of(section_of(timed, "Step 0 timings (ms)"), "compose"), nullptr);

            // Another scenario's hosts replace the panels
            sim::run_files other = two_hosts();
            other.hosts.pop_back();
            panels.set_run(other);
            QCOMPARE(panels.host_panels().count(), 1);
        }

        void show_in_3d()
        {
            wsim::run_history history;
            avis::workbench::ui::layer_model layers{ post() };
            process_panels panels{ history, layers, post() };
            panels.set_run(two_hosts());
            panels.set_run_details(details());
            QVERIFY(posted_.empty());

            panels.setLidarShown("host-a", "roof", true);
            QCOMPARE(posted_.size(), std::size_t{ 1 });
            const auto* shown = std::get_if<wsim::set_lidar_shown>(&posted_.back());
            QVERIFY(shown != nullptr);
            QCOMPARE(shown->host, std::string{ "host-a" });
            QCOMPARE(shown->sensor, std::string{ "roof" });
            QVERIFY(shown->shown);
            QVERIFY(row_of(section_of(panels.host_panels().panels()[0].sections, "Sensor roof"), "lidar")->shown);

            // A new run's observer gets the choice again once loaded
            posted_.clear();
            panels.run_started();
            panels.set_run_details(details());
            QCOMPARE(posted_.size(), std::size_t{ 1 });
            QVERIFY(std::get<wsim::set_lidar_shown>(posted_.back()).shown);

            panels.setLidarShown("host-a", "roof", false);
            QVERIFY(!std::get<wsim::set_lidar_shown>(posted_.back()).shown);
            posted_.clear();
            panels.set_run_details(details());
            QVERIFY(posted_.empty());
        }

        // 12.28: the viewport's context menu
        void capture_and_check()
        {
            wsim::run_history history;
            avis::workbench::ui::layer_model layers{ post() };
            process_panels panels{ history, layers, post() };
            QVERIFY(panels.lidar_models().isEmpty());
            QVERIFY(panels.checkable_lidars().isEmpty());

            // The World's lidar models
            wsim::connection_state state = bound_state();
            state.world->description.sensor_models = {
                { .name = "pinhole", .kind = protocol::world_host::sensor_kind::camera },
                { .name = "raycast_mesh", .kind = protocol::world_host::sensor_kind::lidar }
            };
            panels.set_connections(state);
            QCOMPARE(panels.lidar_models(), QStringList{ "raycast_mesh" });

            // No camera: nothing to capture from
            panels.captureLidar("raycast_mesh");
            QVERIFY(posted_.empty());
            Eigen::Affine3f view = Eigen::Affine3f::Identity();
            view.translate(Eigen::Vector3f{ 1.0f, 2.0f, 3.0f });
            view.rotate(
                Eigen::AngleAxisf{ std::numbers::pi_v<float> / 2.0f, Eigen::Vector3f::UnitX() }); // level, along +y
            panels.set_camera_pose([&] { return avis::workbench::ui::capture_pose(view); });
            panels.captureLidar("raycast_mesh");
            QCOMPARE(posted_.size(), std::size_t{ 1 });
            const auto& capture = std::get<wsim::capture_lidar>(posted_.back());
            QCOMPARE(capture.model, std::string{ "raycast_mesh" });
            QVERIFY(capture.pose.position.isApprox(Eigen::Vector3d{ 1.0, 2.0, 3.0 }));
            // The view looked along +y: the sensor's x turns there, level
            QVERIFY((capture.pose.orientation * Eigen::Vector3f::UnitX()).isApprox(Eigen::Vector3f::UnitY(), 1e-5f));
            QVERIFY((capture.pose.orientation * Eigen::Vector3f::UnitZ()).isApprox(Eigen::Vector3f::UnitZ(), 1e-5f));

            // The hosts' loaded lidars, checked with their model and its parameters
            posted_.clear();
            panels.set_run(two_hosts());
            wsim::run_details loaded = details();
            loaded.hosts[0]->sensors[0].effective_parameters = "rate_hz: 10\nparameters:\n  beams: 16\n";
            panels.set_run_details(loaded);
            const QVariantList lidars = panels.checkable_lidars();
            QCOMPARE(lidars.size(), 1);
            QCOMPARE(lidars[0].toMap()["host"].toString(), QString{ "host-a" });
            QCOMPARE(lidars[0].toMap()["sensor"].toString(), QString{ "roof" });
            panels.checkSensor("host-a", "nowhere");
            QVERIFY(posted_.empty());
            panels.checkSensor("host-a", "roof");
            QCOMPARE(posted_.size(), std::size_t{ 1 });
            const auto& check = std::get<wsim::set_sensor_check>(posted_.back());
            QCOMPARE(check.host, std::string{ "host-a" });
            QCOMPARE(check.sensor, std::string{ "roof" });
            QCOMPARE(check.model, std::string{ "vlp16" });
            QCOMPARE(check.parameters, std::string{ "beams: 16" });
            QCOMPARE(panels.checked_lidar(), QString{ "host-a/roof" });

            panels.checkSensor("", "");
            QVERIFY(std::get<wsim::set_sensor_check>(posted_.back()).host.empty());
            QVERIFY(panels.checked_lidar().isEmpty());

            // Without a parameters block, the whole text
            QCOMPARE(avis::workbench::ui::sensor_model_parameters("beams: 16"), std::string{ "beams: 16" });
        }

        void host_layers()
        {
            wsim::run_history history;
            avis::workbench::ui::layer_model layers{ post() };
            process_panels panels{ history, layers, post() };
            panels.set_run(two_hosts());
            layers.started(
                { { .host = "host-a", .layers = { "planner/candidates" } }, { .host = "host-b", .layers = {} } });
            layers.known({ .host = "host-b", .layers = { "perception" } });

            auto* filter = qobject_cast<avis::workbench::ui::host_layer_filter*>(
                panels.host_panels()
                    .data(panels.host_panels().index(0), avis::workbench::ui::host_panels_model::layers_role)
                    .value<QObject*>());
            QVERIFY(filter != nullptr);
            QAbstractItemModelTester tester{ filter, QAbstractItemModelTester::FailureReportingMode::QtTest };
            QVERIFY(filter->rowCount() > 0);
            for (int row = 0; row < filter->rowCount(); ++row)
            {
                const QModelIndex index = filter->index(row, 0);
                QCOMPARE(index.data(avis::workbench::ui::layer_model::host_role).toString(), QStringLiteral("host-a"));
                QVERIFY(index.data(avis::workbench::ui::layer_model::kind_role).toString() != QStringLiteral("host"));
            }

            // Toggling through the filter turns the layer model's row off
            int layer_row = -1;
            for (int row = 0; row < filter->rowCount(); ++row)
            {
                if (filter->index(row, 0).data(avis::workbench::ui::layer_model::path_role).toString() ==
                    QStringLiteral("planner/candidates"))
                {
                    layer_row = row;
                }
            }
            QVERIFY(layer_row >= 0);
            posted_.clear();
            filter->setChecked(layer_row, false);
            QVERIFY(layers.enabled("host-a").empty());
            QVERIFY(!posted_.empty());

            // The same hosts keep their filter
            panels.set_connections(bound_state());
            QCOMPARE(
                panels.host_panels()
                    .data(panels.host_panels().index(0), avis::workbench::ui::host_panels_model::layers_role)
                    .value<QObject*>(),
                static_cast<QObject*>(filter));
        }

        // The host panel's QML loads with a model's roles, and draws a row per section line and a layer per layer row
        void host_panel_qml()
        {
            wsim::run_history history;
            avis::workbench::ui::layer_model layers{ post() };
            process_panels panels{ history, layers, post() };
            panels.set_run(two_hosts());
            panels.set_connections(bound_state());
            panels.set_run_details(details());
            layers.started({ { .host = "host-a", .layers = { "planner/candidates" } } });

            QQmlEngine engine;
            QQmlComponent component{
                &engine, QUrl::fromLocalFile(QStringLiteral(AVIS_WORKBENCH_QML_DIRECTORY "/HostPanel.qml"))
            };
            if (component.isError())
            {
                QFAIL(qPrintable(component.errorString()));
            }
            const QModelIndex first = panels.host_panels().index(0);
            using roles = avis::workbench::ui::host_panels_model;
            const std::unique_ptr<QObject> panel{ component.createWithInitialProperties(
                { { QStringLiteral("host"), first.data(roles::host_role) },
                  { QStringLiteral("sections"), first.data(roles::sections_role) },
                  { QStringLiteral("layers"), first.data(roles::layers_role) } }) };
            QVERIFY2(panel != nullptr, qPrintable(component.errorString()));
            QCOMPARE(panel->property("host").toString(), QStringLiteral("host-a"));

            // The Show in 3D box of the lidar, and a box per layer row (a Repeater's items are visual children only)
            int show_boxes = 0;
            int layer_boxes = 0;
            std::vector<const QQuickItem*> pending{ qobject_cast<QQuickItem*>(panel.get()) };
            while (!pending.empty())
            {
                const QQuickItem* item = pending.back();
                pending.pop_back();
                const QString text = item->property("text").toString();
                if (text == QStringLiteral("Show in 3D") && item->inherits("QQuickCheckBox") &&
                    item->property("visible").toBool())
                {
                    ++show_boxes;
                }
                if (text.startsWith(QStringLiteral("candidates")) && item->inherits("QQuickCheckBox"))
                {
                    ++layer_boxes;
                }
                for (const QQuickItem* child : item->childItems())
                {
                    pending.push_back(child);
                }
            }
            QCOMPARE(show_boxes, 1);
            QCOMPARE(layer_boxes, 1);
        }
    };
} // namespace

std::unique_ptr<QObject> avis::workbench_ui_tests::make_process_panels_test()
{
    return std::make_unique<process_panels_test>();
}

#include "test_process_panels.moc"
