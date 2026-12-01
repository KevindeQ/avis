// 12.16: error presentation and settings persistence: ui::error_reporter (the fatal path and the banner), the fatal
// dialog's text, the classification of graphics startup failures, and ui::configuration_store

#include "rendering/render_system.h"
#include "shaders/renderer_shader_loading.h"
#include "ui/configuration_store.h"
#include "ui/error_reporter.h"
#include "ui_tests.h"

#include "avis/io/error.h"
#include "avis/rhi/error.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace
{
    namespace ui = avis::workbench::ui;
    using avis::workbench::configuration::workbench_configuration;
    using ui::configuration_store;
    using ui::error_reporter;
    using ui::fatal_error_kind;

    // What the reporter did, in order
    struct reporter_fixture
    {
        std::vector<std::string> events;
        std::vector<ui::fatal_error> shown;
        std::unique_ptr<error_reporter> reporter;

        reporter_fixture()
        {
            reporter = std::make_unique<error_reporter>(
                std::filesystem::path{ "C:/logs/workbench.log" },
                error_reporter::dependencies{
                    .autosave = [this]() { events.emplace_back("autosave"); },
                    .show =
                        [this](const ui::fatal_error& error)
                    {
                        events.emplace_back("show");
                        shown.push_back(error);
                    },
                    .exit = [this](const int code) { events.push_back(std::format("exit {}", code)); },
                });
        }
    };

    class error_presentation_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void graphics_failures_are_classified()
        {
            using avis::rhi::error_kind;
            QCOMPARE(
                ui::classify_graphics_failure(avis::rhi::make_error(error_kind::unsupported_hardware, "SM 6.6")),
                fatal_error_kind::capability);
            QCOMPARE(
                ui::classify_graphics_failure(avis::rhi::make_error(error_kind::unsupported_os, "24H2")),
                fatal_error_kind::capability);
            QCOMPARE(
                ui::classify_graphics_failure(avis::rhi::make_error(error_kind::debug_layer_unavailable, "SDK")),
                fatal_error_kind::capability);

            avis::error shaders = avis::io::make_error(
                avis::io::error_kind::not_found,
                std::format(
                    "{}: manifest.yaml not found in D:/avis/data", avis::workbench::shaders::shader_loading_step));
            QCOMPARE(ui::classify_graphics_failure(shaders), fatal_error_kind::shaders);

            QCOMPARE(
                ui::classify_graphics_failure(avis::rhi::make_error(error_kind::out_of_memory, "the renderer")),
                fatal_error_kind::startup);
        }

        void the_dialog_names_the_kind_message_and_log()
        {
            const ui::fatal_error lost{ .kind = fatal_error_kind::device_lost,
                                        .message = "present: the D3D12 device was removed",
                                        .log_file = "C:/logs/workbench.log" };
            QCOMPARE(ui::fatal_error_title(lost.kind), QStringLiteral("The graphics device was lost"));
            const QString text = ui::fatal_error_text(lost);
            QVERIFY(text.startsWith(QStringLiteral("present: the D3D12 device was removed")));
            QVERIFY(text.contains(QStringLiteral("The log has the details: C:")));
            QVERIFY(text.contains(QStringLiteral("workbench.log")));
            QVERIFY(text.endsWith(QStringLiteral("The Workbench will now close.")));

            // A configuration error comes before the log: none is named
            const ui::fatal_error configuration{
                .kind = fatal_error_kind::configuration,
                .message = "workbench.yaml:12:16: render.shadows.cascades: expected 1 to 4, got 6"
            };
            QVERIFY(!ui::fatal_error_text(configuration).contains(QStringLiteral("log")));
            QCOMPARE(
                ui::fatal_error_title(fatal_error_kind::shaders),
                QStringLiteral("The renderer's shaders could not be loaded"));
            QCOMPARE(ui::fatal_error_title(fatal_error_kind::startup), QStringLiteral("The Workbench could not start"));
        }

        void a_lost_device_autosaves_then_shows_the_dialog_then_exits()
        {
            reporter_fixture fixture;
            QSignalSpy fatal_changed{ fixture.reporter.get(), &error_reporter::fatal_changed };

            fixture.reporter->report_fatal(fatal_error_kind::device_lost, "the D3D12 device was removed");
            QVERIFY(fixture.reporter->has_fatal());
            QCOMPARE(fatal_changed.count(), 1);
            // The autosave at once; the dialog and the exit from the event loop
            QCOMPARE(fixture.events, std::vector<std::string>{ "autosave" });

            QTRY_COMPARE(fixture.events.size(), std::size_t{ 3 });
            QCOMPARE(fixture.events, (std::vector<std::string>{ "autosave", "show", "exit 1" }));
            QCOMPARE(fixture.shown.size(), std::size_t{ 1 });
            QCOMPARE(fixture.shown[0].kind, fatal_error_kind::device_lost);
            QCOMPARE(fixture.shown[0].message, std::string{ "the D3D12 device was removed" });
            QCOMPARE(fixture.shown[0].log_file, std::filesystem::path{ "C:/logs/workbench.log" });
        }

        void the_first_fatal_error_wins_and_startup_errors_dont_autosave()
        {
            reporter_fixture fixture;
            fixture.reporter->show_banner(QStringLiteral("a banner"), {});
            fixture.reporter->report_fatal(fatal_error_kind::shaders, "manifest.yaml:14:12: shaders[1].stage");
            fixture.reporter->report_fatal(fatal_error_kind::device_lost, "later");
            QVERIFY(!fixture.reporter->banner_shown()); // a fatal error takes the banner down

            QTRY_COMPARE(fixture.events.size(), std::size_t{ 2 });
            QCoreApplication::processEvents();
            QCOMPARE(fixture.events, (std::vector<std::string>{ "show", "exit 1" }));
            QCOMPARE(fixture.shown[0].kind, fatal_error_kind::shaders);
        }

        void the_banner_shows_its_actions_and_hides_before_running_one()
        {
            reporter_fixture fixture;
            error_reporter& reporter = *fixture.reporter;
            QSignalSpy changed{ &reporter, &error_reporter::banner_changed };
            QVERIFY(!reporter.banner_shown());

            std::vector<QString> ran;
            bool shown_while_running = true;
            reporter.show_banner(
                QStringLiteral("The Driver hasn't answered step 42"),
                { { .id = QStringLiteral("retry"),
                    .text = QStringLiteral("Retry Step"),
                    .run =
                        [&]()
                    {
                        shown_while_running = reporter.banner_shown();
                        ran.push_back(QStringLiteral("retry"));
                    } },
                  { .id = QStringLiteral("stop"),
                    .text = QStringLiteral("Stop"),
                    .run = [&]() { ran.push_back(QStringLiteral("stop")); } } });
            QVERIFY(reporter.banner_shown());
            QCOMPARE(reporter.banner_message(), QStringLiteral("The Driver hasn't answered step 42"));
            const QVariantList actions = reporter.banner_actions();
            QCOMPARE(actions.size(), 2);
            QCOMPARE(actions[0].toMap()[QStringLiteral("id")].toString(), QStringLiteral("retry"));
            QCOMPARE(actions[1].toMap()[QStringLiteral("text")].toString(), QStringLiteral("Stop"));
            QCOMPARE(changed.count(), 1);

            reporter.triggerBannerAction(QStringLiteral("retry"));
            QCOMPARE(ran, std::vector<QString>{ QStringLiteral("retry") });
            QVERIFY(!shown_while_running);
            QVERIFY(!reporter.banner_shown());
            QVERIFY(reporter.banner_actions().isEmpty());
            QCOMPARE(changed.count(), 2);

            // A newer banner replaces the one shown; ✕ and unknown ids only hide it
            reporter.show_banner(
                QStringLiteral("first"), { { .id = QStringLiteral("a"), .text = QStringLiteral("A") } });
            reporter.show_banner(QStringLiteral("second"), {});
            QCOMPARE(reporter.banner_message(), QStringLiteral("second"));
            QVERIFY(reporter.banner_actions().isEmpty());
            reporter.dismissBanner();
            QVERIFY(!reporter.banner_shown());
            reporter.show_banner(QStringLiteral("third"), {});
            reporter.triggerBannerAction(QStringLiteral("missing"));
            QVERIFY(!reporter.banner_shown());
            QCOMPARE(ran.size(), std::size_t{ 1 });
            QVERIFY(!reporter.has_fatal());
            QVERIFY(fixture.events.empty());
        }

        void the_store_writes_a_burst_of_changes_once()
        {
            std::vector<workbench_configuration> written;
            configuration_store store{ {},
                                       "workbench.yaml",
                                       std::chrono::milliseconds{ 50 },
                                       [&](const workbench_configuration& configuration,
                                           const std::filesystem::path&) -> avis::result<void>
                                       {
                                           written.push_back(configuration);
                                           return {};
                                       } };

            // No change, no write
            store.update([](workbench_configuration&) {});
            QVERIFY(!store.pending());

            store.update([](workbench_configuration& configuration) { configuration.render.taa.enabled = false; });
            store.update([](workbench_configuration& configuration) { configuration.render.exposure.ev100 = 9.0f; });
            store.update([](workbench_configuration& configuration) { configuration.render.exposure.ev100 = 10.0f; });
            QVERIFY(store.pending());
            QVERIFY(written.empty());
            QTRY_COMPARE(written.size(), std::size_t{ 1 });
            QVERIFY(!store.pending());
            QCOMPARE(written[0].render.taa.enabled, false);
            QCOMPARE(written[0].render.exposure.ev100, 10.0f);

            // flush() writes at once, and only what's pending
            store.set_last_used({ .world = "world-7", .hosts = { { "host-a", "dh-1" } } });
            QVERIFY(store.flush());
            QCOMPARE(written.size(), std::size_t{ 2 });
            QCOMPARE(written[1].ui.last_used.world, std::string{ "world-7" });
            QCOMPARE(written[1].ui.last_used.hosts.at("host-a"), std::string{ "dh-1" });
            QVERIFY(store.flush());
            QCOMPARE(written.size(), std::size_t{ 2 });
        }

        void the_store_flushes_on_destruction_and_keeps_a_failed_write_pending()
        {
            std::vector<workbench_configuration> written;
            bool failing = true;
            {
                configuration_store store{ {},
                                           "workbench.yaml",
                                           std::chrono::hours{ 1 },
                                           [&](const workbench_configuration& configuration,
                                               const std::filesystem::path&) -> avis::result<void>
                                           {
                                               if (failing)
                                               {
                                                   return std::unexpected{ avis::io::make_error(
                                                       avis::io::error_kind::permission_denied, "read-only") };
                                               }
                                               written.push_back(configuration);
                                               return {};
                                           } };
                store.update([](workbench_configuration& configuration) { configuration.render.taa.enabled = false; });
                QVERIFY(!store.flush());
                QVERIFY(store.pending());
                failing = false;
                store.update([](workbench_configuration& configuration)
                             { configuration.screenshots.include_debug_view = true; });
            }
            QCOMPARE(written.size(), std::size_t{ 1 });
            QCOMPARE(written[0].render.taa.enabled, false);
            QCOMPARE(written[0].screenshots.include_debug_view, true);
        }

        void the_store_keeps_recent_files_and_saves_them()
        {
            QTemporaryDir directory;
            const std::filesystem::path path =
                std::filesystem::path{ directory.path().toStdWString() } / "workbench.yaml";
            {
                configuration_store store{ {}, path };
                QSignalSpy changed{ &store, &configuration_store::recent_files_changed };
                QVERIFY(store.recent_files().isEmpty());
                for (int index = 0; index < 12; ++index)
                {
                    store.add_recent_file(std::format("E:/scenarios/s{}.yaml", index));
                }
                store.add_recent_file("E:/Scenarios/S4.yaml");
                QCOMPARE(changed.count(), 13);
                const QStringList files = store.recent_files();
                QCOMPARE(files.size(), 10);
                QVERIFY(files[0].endsWith(QStringLiteral("S4.yaml")));
                QVERIFY(files[1].endsWith(QStringLiteral("s11.yaml")));
                QCOMPARE(files.count(QStringLiteral("E:/scenarios/s4.yaml")), 0);

                // Nothing changes on a store without a path either way; this one writes when it goes
            }
            auto loaded = avis::workbench::configuration::load_workbench_configuration(path);
            QVERIFY(loaded.has_value());
            QCOMPARE(loaded->configuration.ui.recent_files.size(), std::size_t{ 10 });
            QCOMPARE(loaded->configuration.ui.recent_files[0], std::filesystem::path{ "E:/Scenarios/S4.yaml" });

            configuration_store reloaded{ loaded->configuration, path };
            QSignalSpy changed{ &reloaded, &configuration_store::recent_files_changed };
            reloaded.clearRecentFiles();
            QCOMPARE(changed.count(), 1);
            QVERIFY(reloaded.recent_files().isEmpty());
            QVERIFY(reloaded.flush());
            QVERIFY(
                avis::workbench::configuration::load_workbench_configuration(path)
                    ->configuration.ui.recent_files.empty());
        }
    };
} // namespace

namespace avis::workbench_ui_tests
{
    std::unique_ptr<QObject> make_error_presentation_test()
    {
        return std::make_unique<error_presentation_test>();
    }
} // namespace avis::workbench_ui_tests

#include "test_error_presentation.moc"
