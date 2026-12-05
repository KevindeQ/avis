// 12.25: the run editor (ui::run_editor_model), its undo commands, the run file model and the run provider's checks

#include "helpers/runtime_fixture.h"
#include "simulation/open_run_provider.h"
#include "ui/parameter_yaml.h"
#include "ui/run_editor_model.h"
#include "ui_tests.h"

#include "avis/simulation/parameter_schema.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <variant>

namespace
{
    namespace sim = avis::simulation;
    using avis::workbench::ui::run_editor_model;

    class run_commands_test final : public QObject
    {
        Q_OBJECT

    private:
        std::optional<avis::runtime> runtime_;
        std::unique_ptr<QTemporaryDir> folder_;

        // The fixture run, copied so saving doesn't touch the source tree
        std::filesystem::path copy_runs()
        {
            folder_ = std::make_unique<QTemporaryDir>();
            const std::filesystem::path target{ folder_->path().toStdWString() };
            std::filesystem::copy(
                std::filesystem::path{ AVIS_TEST_RUNS_DIRECTORY }, target, std::filesystem::copy_options::recursive);
            return target / "scenarios" / "lane_follower.avis.yaml";
        }

        static int row_of(const run_editor_model& editor, const QString& path)
        {
            for (std::size_t i = 0; i < editor.fields().size(); ++i)
            {
                if (editor.fields()[i].path == path)
                {
                    return static_cast<int>(i);
                }
            }
            return -1;
        }

        static QString value_of(const run_editor_model& editor, const QString& path)
        {
            const int row = row_of(editor, path);
            return row < 0 ? QStringLiteral("<no row>") : editor.fields()[static_cast<std::size_t>(row)].value;
        }

        static int tab_of_kind(run_editor_model& editor, const sim::run_file_kind kind)
        {
            const auto tabs = editor.files().document().tabs();
            for (std::size_t i = 0; i < tabs.size(); ++i)
            {
                if (tabs[i].file.kind == kind)
                {
                    return static_cast<int>(i);
                }
            }
            return -1;
        }

        static sim::parameter_schema schema(const std::string_view text)
        {
            auto parsed = sim::parse_parameter_schema(text);
            if (!parsed)
            {
                qFatal("the test schema doesn't parse: %s", parsed.error().message.c_str());
            }
            return *parsed;
        }

    private Q_SLOTS:
        void initTestCase()
        {
            runtime_.emplace(avis::tests::small_runtime_configuration());
        }

        void cleanupTestCase()
        {
            runtime_.reset();
        }

        void opens_the_fixture_run()
        {
            run_editor_model editor{ avis::runtime::io_context() };
            QAbstractItemModelTester tester{ &editor, QAbstractItemModelTester::FailureReportingMode::QtTest };
            QSignalSpy hosts{ &editor, &run_editor_model::scenario_hosts_changed };
            QVERIFY(editor.openPath(QString::fromStdWString(copy_runs().wstring())));
            QCOMPARE(editor.tabs().size(), 3);
            QCOMPARE(editor.tabs()[0], QStringLiteral("Scenario"));
            QCOMPARE(editor.tabs()[2], QStringLiteral("Host Setup (host-a)"));
            QCOMPARE(hosts.count(), 1);
            QCOMPARE(hosts.at(0).at(0).toStringList(), QStringList{ QStringLiteral("host-a") });
            QCOMPARE(value_of(editor, QStringLiteral("name")), QStringLiteral("Fixture: lane follower"));
            QCOMPARE(value_of(editor, QStringLiteral("simulation.timestep")), QStringLiteral("20ms"));
            QCOMPARE(value_of(editor, QStringLiteral("hosts[0].spawn")), QStringLiteral("start"));
        }

        // Undo and redo restore every edited field across tabs
        void undo_and_redo_across_tabs()
        {
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(copy_runs().wstring())));
            const sim::run_files& run = editor.files().document().files();

            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("name")), QStringLiteral("Edited")));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("simulation.timestep")), QStringLiteral("10ms")));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("hosts[0].id")), QStringLiteral("ego")));

            editor.set_current_tab(tab_of_kind(editor, sim::run_file_kind::world_setup));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("world.name")), QStringLiteral("Edited world")));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("world.actors.recorded")), QStringLiteral("false")));
            QVERIFY(
                editor.setValue(row_of(editor, QStringLiteral("world.spawns[0].pose")), QStringLiteral("1, 2, 90deg")));

            editor.set_current_tab(tab_of_kind(editor, sim::run_file_kind::host_setup));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("ego.actuation_delay")), QStringLiteral("3")));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("ego.sensors[0].rate_hz")), QStringLiteral("25")));
            QVERIFY(editor.setValue(
                row_of(editor, QStringLiteral("ego.model.parameters")), QStringLiteral("target_speed: 5\n")));
            editor.addSensor();
            QCOMPARE(editor.undo_stack().count(), 10);
            QVERIFY(editor.dirty());

            const sim::scenario& s = *run.scenario_file.parsed.value;
            const sim::world_setup& w = *run.world_file->parsed.value;
            const auto host = [&run]() -> const sim::host_setup& { return *run.hosts[0].setup.parsed.value; };
            QCOMPARE(s.name, std::string{ "Edited" });
            QCOMPARE(s.simulation.timestep, sim::simulation_duration{ std::chrono::milliseconds{ 10 } });
            QCOMPARE(s.hosts[0].id, std::string{ "ego" });
            QCOMPARE(w.name, std::string{ "Edited world" });
            QCOMPARE(w.actors.recorded, false);
            QVERIFY(std::holds_alternative<sim::pose_spawn>(w.spawns[0].placement));
            QCOMPARE(host().actuation_delay, 3u);
            QCOMPARE(host().sensors.size(), std::size_t{ 2 });
            QCOMPARE(host().sensors[0].rate_hz, std::optional<double>{ 25.0 });
            QCOMPARE(host().model.parameters, std::string{ "target_speed: 5\n" });

            while (editor.can_undo())
            {
                editor.undo();
            }
            QCOMPARE(s.name, std::string{ "Fixture: lane follower" });
            QCOMPARE(s.simulation.timestep, sim::simulation_duration{ std::chrono::milliseconds{ 20 } });
            QCOMPARE(s.hosts[0].id, std::string{ "host-a" });
            QCOMPARE(w.name, std::string{ "Fixture world" });
            QCOMPARE(w.actors.recorded, true);
            QVERIFY(std::holds_alternative<sim::route_spawn>(w.spawns[0].placement));
            QCOMPARE(host().actuation_delay, 0u);
            QCOMPARE(host().sensors.size(), std::size_t{ 1 });
            QCOMPARE(host().sensors[0].rate_hz, std::optional<double>{ 50.0 });
            QCOMPARE(host().model.parameters, std::string{ "target_speed: 8.0" });

            while (editor.can_redo())
            {
                editor.redo();
            }
            QCOMPARE(s.name, std::string{ "Edited" });
            QCOMPARE(s.hosts[0].id, std::string{ "ego" });
            QCOMPARE(w.actors.recorded, false);
            QVERIFY(std::holds_alternative<sim::pose_spawn>(w.spawns[0].placement));
            QCOMPARE(host().actuation_delay, 3u);
            QCOMPARE(host().sensors.size(), std::size_t{ 2 });
            QCOMPARE(host().model.parameters, std::string{ "target_speed: 5\n" });
        }

        // Edits are refused outside `stopped`, apart from the visualization's
        void edits_refused_unless_stopped()
        {
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(copy_runs().wstring())));
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("name")), QStringLiteral("Before")));

            editor.set_stopped(false);
            QVERIFY(!editor.editing_allowed());
            QVERIFY(!editor.setValue(row_of(editor, QStringLiteral("name")), QStringLiteral("While running")));
            QVERIFY(editor.message().contains(QStringLiteral("stopped")));
            QCOMPARE(editor.files().document().files().scenario_file.parsed.value->name, std::string{ "Before" });
            QVERIFY(!editor.fields()[static_cast<std::size_t>(row_of(editor, QStringLiteral("name")))].presentation);
            QVERIFY(
                !editor.index(row_of(editor, QStringLiteral("name"))).data(run_editor_model::editable_role).toBool());

            // Undo is an edit too
            editor.undo();
            QCOMPARE(editor.files().document().files().scenario_file.parsed.value->name, std::string{ "Before" });

            // A presentation edit
            const int colour = row_of(editor, QStringLiteral("visualization.lidar.color_mode"));
            QVERIFY(editor.index(colour).data(run_editor_model::editable_role).toBool());
            QVERIFY(editor.setValue(colour, QStringLiteral("height")));
            QCOMPARE(
                editor.files().document().files().scenario_file.parsed.value->visualization.lidar.color_mode,
                sim::lidar_color_mode::height);

            // The document refuses on its own too (04 §2.7's second line of defence)
            QVERIFY(!editor.files().document().set_scenario_name("direct"));

            editor.set_stopped(true);
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("name")), QStringLiteral("After")));
        }

        // Seconds typed in a frame field round to the nearest frame
        void seconds_round_to_the_nearest_frame()
        {
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(copy_runs().wstring())));
            QVERIFY(editor.files().document().set_window(sim::frame_window{ 0, 300 }));
            sim::world_catalogue world;
            sim::catalogue_world entry;
            entry.id = "synthetic_small";
            entry.recorded_time = { .start = std::chrono::seconds{ 100 }, .end = std::chrono::seconds{ 130 } };
            entry.frame_count = 301; // 10 frames a second
            world.worlds.push_back(entry);
            editor.set_catalogues(world, {});
            editor.set_current_tab(tab_of_kind(editor, sim::run_file_kind::world_setup));

            const int start = row_of(editor, QStringLiteral("world.window.frames.start"));
            const int end = row_of(editor, QStringLiteral("world.window.frames.end"));
            QVERIFY(start >= 0 && end >= 0);
            QCOMPARE(editor.fields()[static_cast<std::size_t>(end)].kind, QStringLiteral("frame"));
            QVERIFY(editor.fields()[static_cast<std::size_t>(end)].hint.contains(QStringLiteral("30.00 s")));

            QCOMPARE(editor.check(start, QStringLiteral("12.34s")), QString{});
            QVERIFY(editor.setValue(start, QStringLiteral("12.34s")));
            QCOMPARE(
                std::get<sim::frame_window>(editor.files().document().files().world_file->parsed.value->window).start,
                std::uint64_t{ 123 });
            QVERIFY(editor.setValue(start, QStringLiteral("12.36s")));
            QCOMPARE(
                std::get<sim::frame_window>(editor.files().document().files().world_file->parsed.value->window).start,
                std::uint64_t{ 124 });
            QVERIFY(editor.setValue(end, QStringLiteral("250")));
            QCOMPARE(
                std::get<sim::frame_window>(editor.files().document().files().world_file->parsed.value->window).end,
                std::uint64_t{ 250 });
            QVERIFY(!editor.check(start, QStringLiteral("soon")).isEmpty());

            // Without a frame count, seconds can't be converted
            editor.set_catalogues(std::nullopt, {});
            QVERIFY(editor.check(start, QStringLiteral("12s")).contains(QStringLiteral("frame count")));
        }

        // A schema range refuses an out-of-range value as you type
        void schema_range_checked_as_you_type()
        {
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(copy_runs().wstring())));
            sim::host_catalogue host;
            host.host_id = "driver-host";
            host.models.push_back(
                { .name = "example_lane_follower", .version = "1.0", .schema = schema(R"(avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s }
  pid:
    type: map
    fields:
      kp: { type: number, default: 0.5 }
  mode: { type: enum, values: [fast, precise], default: fast }
)") });
            editor.set_catalogues(sim::world_catalogue{}, { host });
            editor.set_current_tab(tab_of_kind(editor, sim::run_file_kind::host_setup));

            const int speed = row_of(editor, QStringLiteral("host-a.model.parameters.target_speed"));
            QVERIFY(speed >= 0);
            QCOMPARE(value_of(editor, QStringLiteral("host-a.model.parameters.target_speed")), QStringLiteral("8.0"));
            QVERIFY(editor.fields()[static_cast<std::size_t>(speed)].hint.contains(QStringLiteral("m/s")));
            QCOMPARE(editor.check(speed, QStringLiteral("12")), QString{});
            QVERIFY(editor.check(speed, QStringLiteral("45")).contains(QStringLiteral("maximum")));
            QVERIFY(!editor.check(speed, QStringLiteral("fast")).isEmpty());
            QVERIFY(!editor.setValue(speed, QStringLiteral("45")));
            QCOMPARE(editor.undo_stack().count(), 0);

            QCOMPARE(row_of(editor, QStringLiteral("host-a.model.parameters.mode")) >= 0, true);
            QCOMPARE(
                editor
                    .fields()[static_cast<std::size_t>(row_of(editor, QStringLiteral("host-a.model.parameters.mode")))]
                    .kind,
                QStringLiteral("choice"));

            // A valid value rewrites the block; a nested field creates its map; empty takes the default
            QVERIFY(editor.setValue(speed, QStringLiteral("12")));
            QVERIFY(editor.setValue(
                row_of(editor, QStringLiteral("host-a.model.parameters.pid.kp")), QStringLiteral("0.7")));
            const std::string block = editor.files().document().files().hosts[0].setup.parsed.value->model.parameters;
            QCOMPARE(avis::workbench::ui::parameter_value_at(block, "target_speed"), std::string{ "12" });
            QCOMPARE(avis::workbench::ui::parameter_value_at(block, "pid.kp"), std::string{ "0.7" });
            QVERIFY(editor.setValue(row_of(editor, QStringLiteral("host-a.model.parameters.pid.kp")), QString{}));
            QCOMPARE(
                avis::workbench::ui::parameter_value_at(
                    editor.files().document().files().hosts[0].setup.parsed.value->model.parameters, "pid.kp"),
                std::string{});
            // The model's parameters are valid; the empty World catalogue has none of the run's world or sensor models
            QVERIFY(
                std::ranges::none_of(
                    editor.problem_list().problems(),
                    [](const sim::diagnostic& d) { return d.path.starts_with("host-a.model"); }));
            QVERIFY(editor.problem_list().errors() > 0);
        }

        // A changed host setup blocks Start until accepted
        void changed_files_block_start()
        {
            const std::filesystem::path scenario = copy_runs();
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(scenario.wstring())));

            // The fixture's world pin is stale on purpose; accept it, and pin the host setup by saving
            QVERIFY(!editor.changed_files().isEmpty());
            editor.acceptChanges();
            QVERIFY(editor.changed_files().isEmpty());
            QVERIFY(editor.save());
            QVERIFY(!editor.dirty());
            const auto refusal = editor.files().start_refusal();
            QVERIFY(!refusal || refusal->find("changed") == std::string::npos);

            // The host setup changes on disk
            {
                std::ofstream host{ scenario.parent_path().parent_path() / "hosts" / "lane_follower.yaml",
                                    std::ios::app };
                host << "# changed outside the Workbench\n";
            }
            QVERIFY(editor.revertRun());
            QCOMPARE(editor.changed_files().size(), 1);
            QVERIFY(editor.changed_files()[0].contains(QStringLiteral("hosts[0].hash")));
            const auto blocked = editor.files().start_refusal();
            QVERIFY(blocked && blocked->find("changed") != std::string::npos);

            // Start asks the provider, which says the same
            avis::workbench::simulation::open_run_provider provider;
            provider.set_run(
                std::make_shared<const sim::run_files>(editor.files().document().files()),
                editor.files().start_refusal());
            auto prepared = provider.prepare([] {});
            QVERIFY(!prepared);
            QVERIFY(prepared.error().message.find("changed") != std::string::npos);

            editor.acceptChanges();
            QVERIFY(editor.changed_files().isEmpty());
            QVERIFY(editor.dirty()); // the new pin is written by the next save
            const auto accepted = editor.files().start_refusal();
            QVERIFY(!accepted || accepted->find("changed") == std::string::npos);
            provider.set_run(
                std::make_shared<const sim::run_files>(editor.files().document().files()),
                editor.files().start_refusal());
            prepared = provider.prepare([] {});
            QVERIFY(!prepared);
            QVERIFY(prepared.error().message.find("changed") == std::string::npos); // no connection now
        }

        // Save As moves a file and rewrites the references to it; the problems list jumps to its tab
        void save_as_and_problems()
        {
            const std::filesystem::path scenario = copy_runs();
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(scenario.wstring())));
            editor.acceptChanges();
            const std::filesystem::path moved = scenario.parent_path().parent_path() / "moved" / "run.avis.yaml";
            std::filesystem::create_directories(moved.parent_path());
            QVERIFY(editor.saveAs(QUrl::fromLocalFile(QString::fromStdWString(moved.wstring()))));
            QVERIFY(std::filesystem::exists(moved));
            QCOMPARE(
                editor.files().document().files().scenario_file.parsed.value->world.path,
                std::string{ "../worlds/small.yaml" });
            QVERIFY(editor.openPath(QString::fromStdWString(moved.wstring())));
            QVERIFY(editor.changed_files().isEmpty());

            // A local problem on a spawn
            editor.set_current_tab(tab_of_kind(editor, sim::run_file_kind::world_setup));
            QVERIFY(
                editor.setValue(row_of(editor, QStringLiteral("world.spawns[0].on_route")), QStringLiteral("nowhere")));
            const auto& problems = editor.problem_list().problems();
            const auto found = std::ranges::find_if(
                problems, [](const sim::diagnostic& d) { return d.path.starts_with("world.spawns[0]"); });
            QVERIFY(found != problems.end());
            const QString path = QString::fromStdString(found->path); // a tab change rebuilds the list
            editor.set_current_tab(0);
            editor.jumpTo(path);
            QCOMPARE(editor.current_tab(), tab_of_kind(editor, sim::run_file_kind::world_setup));
            QVERIFY(editor.indexOfPath(editor.focus_path()) >= 0);
            QVERIFY(!editor.index(row_of(editor, QStringLiteral("world.spawns[0].on_route")))
                         .data(run_editor_model::problem_role)
                         .toString()
                         .isEmpty());
        }

        // Spawn picking: a ray down onto the ground plane makes a pose spawn there, facing the view
        void spawn_picking()
        {
            run_editor_model editor{ avis::runtime::io_context() };
            QVERIFY(editor.openPath(QString::fromStdWString(copy_runs().wstring())));
            QVERIFY(!editor.ground_clicked({ 0, 0, 10 }, { 0, 0, -1 })); // nothing armed

            editor.pickSpawn(-2);
            QVERIFY(editor.ground_clicked({ 0, 0, 10 }, Eigen::Vector3f{ 1, 0, -1 }.normalized()));
            QCOMPARE(editor.picking_spawn(), -1);
            const auto& spawns = editor.files().document().files().world_file->parsed.value->spawns;
            QCOMPARE(spawns.size(), std::size_t{ 2 });
            const auto& pose = std::get<sim::pose_spawn>(spawns[1].placement).pose;
            QVERIFY(std::abs(pose.x - 10.0) < 1e-4);
            QVERIFY(std::abs(pose.y) < 1e-4);
            QVERIFY(!pose.z); // on the ground (02a §6.2)

            editor.pickSpawn(0);
            QVERIFY(editor.ground_clicked({ 5, 5, 2 }, Eigen::Vector3f{ 0, 1, -1 }.normalized()));
            const auto& picked = std::get<sim::pose_spawn>(spawns[0].placement).pose;
            QVERIFY(std::abs(picked.x - 5.0) < 1e-4 && std::abs(picked.y - 7.0) < 1e-4);
            QCOMPARE(picked.yaw, sim::angle::from_degrees(90.0));
            editor.undo();
            QVERIFY(std::holds_alternative<sim::route_spawn>(spawns[0].placement));
        }
    };
} // namespace

std::unique_ptr<QObject> avis::workbench_ui_tests::make_run_commands_test()
{
    return std::make_unique<run_commands_test>();
}

#include "test_run_commands.moc"
