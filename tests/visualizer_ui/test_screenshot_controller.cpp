// 12.15: ui::screenshot_controller, the screenshots' names, requests, settings and toasts

#include "ui/screenshot_controller.h"
#include "ui_tests.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace
{
    namespace rendering = avis::visualizer::rendering;
    using avis::visualizer::configuration::screenshot_settings;
    using avis::visualizer::ui::screenshot_controller;
    using avis::visualizer::ui::screenshot_file_name;
    using avis::visualizer::ui::screenshot_folder;
    using avis::visualizer::ui::unique_screenshot_path;

    struct fixture
    {
        QTemporaryDir directory;
        std::vector<rendering::screenshot_request> requests;
        std::vector<screenshot_settings> saved;
        bool running = true;
        std::unique_ptr<screenshot_controller> controller;

        fixture()
        {
            screenshot_settings settings;
            settings.folder = std::filesystem::path{ directory.path().toStdWString() } / "shots";
            controller = std::make_unique<screenshot_controller>(
                settings,
                screenshot_controller::dependencies{
                    .request =
                        [this](rendering::screenshot_request request)
                    {
                        if (!running)
                        {
                            return false;
                        }
                        requests.push_back(std::move(request));
                        return true;
                    },
                    .metadata =
                        [](const bool window)
                    {
                        return rendering::screenshot_metadata{ .scenario = "demo",
                                                               .step = 617,
                                                               .simulation_time = 12.34,
                                                               .camera_pose = window ? "camera" : "" };
                    },
                    .save = [this](const screenshot_settings& value) { saved.push_back(value); },
                });
        }
    };

    class screenshot_controller_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void file_names_follow_the_renderer_design()
        {
            const QDateTime time{ QDate{ 2026, 11, 11 }, QTime{ 9, 5, 7 } };
            QCOMPARE(
                screenshot_file_name("highway", 617, time), QStringLiteral("avis-highway-step617-20261111-090507.png"));
            QCOMPARE(
                screenshot_file_name("my run/2:", 0, time), QStringLiteral("avis-my_run_2_-step0-20261111-090507.png"));
            QCOMPARE(screenshot_file_name("", 3, time), QStringLiteral("avis-untitled-step3-20261111-090507.png"));
        }

        void folders_and_unique_paths()
        {
            QCOMPARE(screenshot_folder("D:/shots"), std::filesystem::path{ "D:/shots" });
            QCOMPARE(screenshot_folder({}).filename(), std::filesystem::path{ "Avis" });

            QTemporaryDir directory;
            const std::filesystem::path folder{ directory.path().toStdWString() };
            const QString name = QStringLiteral("avis-demo-step1-20261111-090507.png");
            QCOMPARE(unique_screenshot_path(folder, name), folder / name.toStdWString());

            QFile existing{ QString::fromStdWString((folder / name.toStdWString()).wstring()) };
            QVERIFY(existing.open(QIODevice::WriteOnly));
            existing.close();
            const std::filesystem::path second = folder / "avis-demo-step1-20261111-090507-2.png";
            QCOMPARE(unique_screenshot_path(folder, name), second);
            QCOMPARE(
                unique_screenshot_path(folder, name, { second }), folder / "avis-demo-step1-20261111-090507-3.png");
        }

        void the_viewport_is_requested_from_the_renderer()
        {
            fixture test;
            QSignalSpy toasts{ test.controller.get(), &screenshot_controller::toast_requested };

            test.controller->captureViewport();
            QCOMPARE(test.requests.size(), std::size_t{ 1 });
            const rendering::screenshot_request first = test.requests.back();
            QCOMPARE(first.mode, rendering::screenshot_mode::viewport);
            QCOMPARE(first.include_debug_blit, false);
            QCOMPARE(first.metadata.scenario, std::string{ "demo" });
            QCOMPARE(first.metadata.step, 617u);
            QVERIFY(first.metadata.camera_pose.empty()); // the renderer fills its own
            QVERIFY(std::filesystem::is_directory(first.path.parent_path())); // created
            QVERIFY(first.path.filename().string().starts_with("avis-demo-step617-"));
            QCOMPARE(first.path.extension(), std::filesystem::path{ ".png" });

            // A second one in the same second gets its own name, and the tick includes the debug view
            test.controller->set_include_debug_view(true);
            QCOMPARE(test.saved.size(), std::size_t{ 1 });
            QCOMPARE(test.saved.back().include_debug_view, true);
            test.controller->captureViewport();
            QCOMPARE(test.requests.size(), std::size_t{ 2 });
            QVERIFY(test.requests.back().path != first.path);
            QCOMPARE(test.requests.back().include_debug_blit, true);
            QVERIFY(test.requests.back().id != first.id);

            // Results become toasts: written, failed; another id is ignored
            test.controller->add_results({ { .id = first.id, .path = first.path } });
            QCOMPARE(toasts.count(), 1);
            QVERIFY(toasts.back().at(0).toString().startsWith(QStringLiteral("Viewport screenshot saved: avis-demo")));
            QCOMPARE(toasts.back().at(1).toString(), QString::fromStdWString(first.path.wstring()));
            QCOMPARE(toasts.back().at(2).toBool(), false);

            rendering::screenshot_result failed{ .id = test.requests.back().id, .path = test.requests.back().path };
            failed.failure = avis::make_error(avis::generic_error_kind::logic_error, "out of video memory");
            test.controller->add_results({ failed, { .id = 999 } });
            QCOMPARE(toasts.count(), 2);
            QCOMPARE(toasts.back().at(0).toString(), QStringLiteral("Viewport screenshot failed: out of video memory"));
            QVERIFY(toasts.back().at(1).toString().isEmpty());
            QCOMPARE(toasts.back().at(2).toBool(), true);
        }

        void custom_screenshots_keep_their_size()
        {
            fixture test;
            QSignalSpy toasts{ test.controller.get(), &screenshot_controller::toast_requested };

            test.controller->captureCustom(1920, 1080, true);
            QCOMPARE(test.requests.size(), std::size_t{ 1 });
            QCOMPARE(test.requests.back().mode, rendering::screenshot_mode::custom);
            QCOMPARE(test.requests.back().width, 1920u);
            QCOMPARE(test.requests.back().height, 1080u);
            QCOMPARE(test.requests.back().include_debug_blit, true);
            QCOMPARE(test.saved.size(), std::size_t{ 1 });
            QCOMPARE(test.saved.back().custom.width, 1920u);
            QCOMPARE(test.saved.back().custom.height, 1080u);
            QCOMPARE(test.controller->custom_width(), 1920);

            // The same size again saves nothing
            test.controller->captureCustom(1920, 1080, true);
            QCOMPARE(test.saved.size(), std::size_t{ 1 });

            // Past 8K: refused here, with a toast
            test.controller->captureCustom(7681, 4320, false);
            test.controller->captureCustom(0, 100, false);
            QCOMPARE(test.requests.size(), std::size_t{ 2 });
            QCOMPARE(toasts.count(), 2);
            QVERIFY(toasts.back().at(2).toBool());

            // Without a renderer: a failure toast
            test.running = false;
            test.controller->captureCustom(3840, 2160, false);
            QCOMPARE(toasts.count(), 3);
            QVERIFY(toasts.back().at(0).toString().contains(QStringLiteral("the renderer isn't running")));
        }

        void the_window_needs_a_window()
        {
            fixture test;
            QSignalSpy toasts{ test.controller.get(), &screenshot_controller::toast_requested };
            test.controller->captureWindow();
            QCOMPARE(toasts.count(), 1);
            QCOMPARE(
                toasts.back().at(0).toString(),
                QStringLiteral("Window screenshot failed: there is no window to capture"));
        }

        void presets_are_the_design_sizes()
        {
            const QVariantList presets = screenshot_controller::presets();
            QCOMPARE(presets.size(), 4);
            QCOMPARE(presets.front().toMap().value("width").toInt(), 1920);
            QCOMPARE(presets.back().toMap().value("height").toInt(), 4320);
        }
    };
} // namespace

std::unique_ptr<QObject> avis::visualizer_ui_tests::make_screenshot_controller_test()
{
    return std::make_unique<screenshot_controller_test>();
}

#include "test_screenshot_controller.moc"
