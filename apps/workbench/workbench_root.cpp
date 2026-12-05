#include "workbench_root.h"

#include "configuration/render_settings_yaml.h"
#include "fonts/font_atlas.h"
#include "fonts/font_atlas_loading.h"
#include "log_location.h"
#include "rendering/frame_loop.h"
#include "rendering/render_system.h"
#include "rendering/renderer_shaders.h"
#include "rendering/shared_frame_ring.h"
#include "shaders/renderer_shader_loading.h"
#include "ui/viewport_item.h"
#include "ui/viewport_renderer.h"

#include "avis/log.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/rhi/resources.h"
#include "avis/rhi/shared.h"
#include "avis/runtime.h"
#include "avis/simulation/run_files_protocol.h"
#include "avis/threading/parallel_helpers.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QJSEngine>
#include <QMetaObject>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QScreen>
#include <QUrl>
#include <QWindow>
#include <QWinEventNotifier>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace
{
    namespace rendering = avis::workbench::rendering;

    // The proxy model of 08 §5.1, relative to the data directory
    const std::filesystem::path vehicle_proxy_path = std::filesystem::path{ "data" } / "assets" / "vehicle_proxy.glb";

    // The one controller, set while it's alive (main() creates it)
    workbench_root* instance = nullptr;

    std::filesystem::path executable_directory()
    {
        return std::filesystem::path{ QCoreApplication::applicationDirPath().toStdWString() };
    }

    // The first existing data file: under the working directory (a run from the source tree), then next to the
    // executable. Empty when neither exists.
    std::filesystem::path find_data_file(const std::filesystem::path& relative)
    {
        const std::filesystem::path candidates[] = {
            relative,
            executable_directory() / relative,
        };
        for (const std::filesystem::path& candidate : candidates)
        {
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error))
            {
                return candidate;
            }
        }
        return {};
    }

    // What the View menu and the simulation thread start with: the toggles the last run left (ui.view), otherwise the
    // ones the representation settings give
    avis::workbench::representation::presentation_state
        initial_presentation(const avis::workbench::configuration::workbench_configuration& configuration)
    {
        auto state = avis::workbench::representation::presentation_state::from_settings(configuration.representation);
        if (configuration.ui.view)
        {
            state.apply(*configuration.ui.view);
        }
        return state;
    }

    std::string luid_text(const avis::rhi::adapter_luid luid)
    {
        return std::format("{:08x}:{:08x}", static_cast<std::uint32_t>(luid.high), luid.low);
    }
} // namespace

workbench_root::workbench_root(
    avis::workbench::configuration::workbench_configuration configuration,
    std::filesystem::path configuration_path,
    const bool demo_scene) :
    errors_{ workbench_log::file_path(),
             { .autosave = [this]() { autosave_scenario(); },
               .show = [this](const avis::workbench::ui::fatal_error& error)
               { avis::workbench::ui::show_fatal_error_dialog(error, window_); },
               .exit = [](const int code) { QCoreApplication::exit(code); } } },
    settings_{ std::move(configuration), std::move(configuration_path) },
    assets_{ avis::runtime::io_context() },
    selection_{ [this](avis::workbench::simulation::simulation_command command) { post(std::move(command)); } },
    view_{ initial_presentation(settings_.configuration()),
           [this](avis::workbench::simulation::simulation_command command) { post(std::move(command)); } },
    scene_tree_{ [this](avis::workbench::simulation::simulation_command command) { post(std::move(command)); },
                 [this](const avis::scene::entity_category category)
                 { return view_.trails(static_cast<int>(category)); } },
    history_{ static_cast<std::size_t>(settings_.configuration().inspection.signal_history_limit) },
    timeline_{ history_ },
    plots_{ history_ },
    layers_{ [this](avis::workbench::simulation::simulation_command command) { post(std::move(command)); } },
    process_panels_{ history_,
                     layers_,
                     [this](avis::workbench::simulation::simulation_command command) { post(std::move(command)); } },
    run_editor_{ avis::runtime::io_context() },
    connections_{ { .refresh =
                        [this]()
                    {
                        if (connection_thread_ != nullptr)
                        {
                            connection_thread_->refresh();
                        }
                    },
                    .connect =
                        [this](std::string world_id, std::map<std::string, std::string> hosts)
                    {
                        if (connection_thread_ != nullptr)
                        {
                            connection_thread_->connect(std::move(world_id), std::move(hosts));
                        }
                    } } },
    camera_{ simulation_updates_, renderer_updates_, selection_ },
    render_debug_{ [this](std::vector<rendering::debug_selection> blits)
                   {
                       if (frame_loop_ != nullptr)
                       {
                           frame_loop_->set_debug_blits(std::move(blits));
                       }
                   },
                   [this](const rendering::inspector_request request)
                   {
                       if (frame_loop_ != nullptr)
                       {
                           frame_loop_->request_inspection(request);
                       }
                   } },
    render_options_{ settings_.configuration().render,
                     [this](const rendering::render_options& options)
                     {
                         if (frame_loop_ != nullptr)
                         {
                             frame_loop_->set_render_options(options);
                         }
                     } },
    screenshots_{ settings_.configuration().screenshots,
                  { .request =
                        [this](rendering::screenshot_request request)
                    {
                        if (frame_loop_ == nullptr)
                        {
                            return false;
                        }
                        frame_loop_->request_screenshot(std::move(request));
                        return true;
                    },
                    .metadata = [this](const bool window) { return screenshot_metadata(window); },
                    .save =
                        [this](const avis::workbench::configuration::screenshot_settings& settings)
                    {
                        settings_.update([&](avis::workbench::configuration::workbench_configuration& configuration)
                                         { configuration.screenshots = settings; });
                    } } },
    demo_scene_{ demo_scene }
{
    Q_ASSERT(instance == nullptr);
    instance = this;

    // The Log panel sees what's logged from here on (13 §7)
    log_.install();
    log_filter_.setSourceModel(&log_);

    // The selection follows the tree (12 §6); the simulation bar, the clock
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::tree_changes_received,
        &selection_,
        &avis::workbench::ui::selection_model::apply_tree_changes);
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::status_updated,
        &simulation_status_,
        [this]()
        {
            const avis::workbench::simulation::simulation_status& status = simulation_updates_.status();
            simulation_status_.set_status(status);
            inspector_.set_time(status.time);
            show_failure(status.failure);
            const qint64 current = status.local ? -1 : static_cast<qint64>(status.step);
            timeline_.set_current_step(current);
            plots_.set_current_step(current);
            run_editor_.set_stopped(status.state == avis::workbench::simulation::clock_state::stopped);
        });

    // The run editor (12.25): what Start uses, the scenario's hosts for the bindings, File → Recent, the load's
    // problems, and spawn picking on the viewport
    QObject::connect(
        &run_editor_,
        &avis::workbench::ui::run_editor_model::run_changed,
        this,
        [this]()
        {
            run_provider_.set_run(
                std::make_shared<const avis::simulation::run_files>(run_editor_.files().document().files()),
                run_editor_.files().start_refusal());
            process_panels_.set_run(run_editor_.files().document().files());
        });
    QObject::connect(
        &run_editor_,
        &avis::workbench::ui::run_editor_model::scenario_hosts_changed,
        this,
        [this](const QStringList& ids)
        {
            if (connection_thread_ == nullptr)
            {
                return;
            }
            std::vector<std::string> hosts;
            for (const QString& id : ids)
            {
                hosts.push_back(id.toStdString());
            }
            connection_thread_->set_scenario_hosts(std::move(hosts));
            // The local Driver Host runs as the scenario's first host
            if (local_processes_used_ && !ids.isEmpty())
            {
                ensure_local_processes({});
            }
        });
    QObject::connect(
        &run_editor_,
        &avis::workbench::ui::run_editor_model::file_used,
        &settings_,
        [this](const QString& path) { settings_.add_recent_file(std::filesystem::path{ path.toStdWString() }); });
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::load_problems_updated,
        this,
        [this](const std::vector<avis::workbench::simulation::load_problem>& problems)
        { show_load_problems(problems); });
    camera_.set_ground_pick([this](const Eigen::Vector3f& origin, const Eigen::Vector3f& direction)
                            { return run_editor_.ground_clicked(origin, direction); });

    // The run history (12.22): the timeline and the plots read it, the logs get the World's and hosts' records
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::history_start_received,
        this,
        [this](const avis::workbench::simulation::history_start& start)
        {
            history_.clear(start.delta_time);
            process_panels_.run_started();
            timeline_.reset();
            plots_.started(start.plots);
            log_filter_.set_step(-1);
        });
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::history_step_received,
        this,
        [this](const avis::workbench::simulation::history_step& step)
        {
            history_.append(step);
            timeline_.appended(step.markers.size());
            plots_.appended();
            process_panels_.step_appended();
        });
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::history_marker_received,
        this,
        [this](const avis::workbench::simulation::history_marker& marker)
        {
            const bool at_end =
                history_.markers().empty() || history_.markers().back().marker.step <= marker.marker.step;
            history_.add_marker(marker);
            if (at_end)
            {
                timeline_.appended(1);
            }
            else
            {
                timeline_.reset();
            }
        });
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::remote_logs_received,
        &log_,
        [this](const std::vector<avis::workbench::simulation::remote_log>& logs)
        {
            std::vector<avis::workbench::ui::log_record> records;
            records.reserve(logs.size());
            for (const avis::workbench::simulation::remote_log& log : logs)
            {
                records.push_back(avis::workbench::ui::to_log_record(log));
            }
            log_.append(std::move(records));
        });

    // The World and host panels (12.26): what the loads replied and the latest telemetry
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::run_details_updated,
        &process_panels_,
        [this](const avis::workbench::simulation::run_details& details) { process_panels_.set_run_details(details); });
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::telemetry_updated,
        &process_panels_,
        [this](const std::vector<avis::workbench::simulation::remote_telemetry>& telemetry)
        { process_panels_.add_telemetry(telemetry); });
    // The viewport's captures (12.28) are taken from the camera
    process_panels_.set_camera_pose(
        [this]() -> std::optional<avis::network::protocol::pose>
        {
            const std::optional<avis::workbench::rendering::camera> camera = camera_.current_camera();
            if (!camera)
            {
                return std::nullopt;
            }
            return avis::workbench::ui::capture_pose(camera->world_from_view);
        });

    // The debug layers (12.23): a run's start state, then the layers the hosts make known
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::layers_start_received,
        &layers_,
        [this](const std::vector<avis::workbench::simulation::host_layers>& enabled) { layers_.started(enabled); });
    QObject::connect(
        &simulation_updates_,
        &avis::workbench::ui::simulation_bridge::layers_known_received,
        &layers_,
        [this](const avis::workbench::simulation::host_layers& known) { layers_.known(known); });

    // A click on a marker (12 §11.4): its entity selected, the log filtered to its step
    timeline_.set_pause_on(pause_on());
    QObject::connect(
        this, &workbench_root::pause_on_changed, &timeline_, [this]() { timeline_.set_pause_on(pause_on()); });
    QObject::connect(
        &timeline_,
        &avis::workbench::ui::timeline_model::marker_activated,
        this,
        [this](const qint64 step, const quint64 entity)
        {
            log_filter_.set_step(step);
            if (entity != 0)
            {
                selection_.select(entity);
            }
        });

    // The scene tree and the inspector (12.14), and the statistics overlay
    using bridge = avis::workbench::ui::simulation_bridge;
    scene_tree_filter_.set_tree(&scene_tree_);
    QObject::connect(
        &simulation_updates_,
        &bridge::tree_changes_received,
        &scene_tree_,
        &avis::workbench::ui::scene_tree_model::apply_tree_changes);
    QObject::connect(
        &simulation_updates_,
        &bridge::stale_changes_received,
        &scene_tree_,
        &avis::workbench::ui::scene_tree_model::apply_stale_changes);
    const auto update_stale = [this]()
    { inspector_.set_stale(inspector_.has_entity() && simulation_updates_.stale(inspector_.entity_id())); };
    QObject::connect(
        &simulation_updates_,
        &bridge::selected_entity_updated,
        &inspector_,
        [this, update_stale]()
        {
            inspector_.set_entity(simulation_updates_.selected_entity());
            update_stale();
        });
    QObject::connect(&simulation_updates_, &bridge::stale_updated, &inspector_, update_stale);
    QObject::connect(
        &simulation_updates_,
        &bridge::statistics_updated,
        &statistics_,
        [this]()
        { statistics_.set_scene(simulation_updates_.statistics(), simulation_updates_.representation_statistics()); });
    QObject::connect(
        &renderer_updates_,
        &avis::workbench::ui::renderer_bridge::debug_information_updated,
        &statistics_,
        [this]() { statistics_.set_frame(renderer_updates_.debug_information()); });

    // The Render Debug panel and the screenshots (12.15)
    using renderer_bridge = avis::workbench::ui::renderer_bridge;
    QObject::connect(
        &renderer_updates_,
        &renderer_bridge::debug_information_updated,
        &render_debug_,
        [this]() { render_debug_.set_information(renderer_updates_.debug_information()); });
    QObject::connect(
        &renderer_updates_,
        &renderer_bridge::inspections_available,
        &render_debug_,
        [this]() { render_debug_.add_inspections(renderer_updates_.take_inspections()); });
    QObject::connect(
        &renderer_updates_,
        &renderer_bridge::screenshots_available,
        &screenshots_,
        [this]() { screenshots_.add_results(renderer_updates_.take_screenshots()); });

    // UI preferences go back to workbench.yaml as they change (12 §8): the Render menu into `render`, the View menu
    // into ui.view. The store waits a moment for more changes, and everything left is written when the event loop
    // ends, and again (if anything changed since) when the store goes.
    QObject::connect(
        &render_options_,
        &avis::workbench::ui::render_options_model::options_changed,
        &settings_,
        [this]()
        {
            settings_.update([this](avis::workbench::configuration::workbench_configuration& configuration)
                             { render_options_.apply_to(configuration.render); });
        });
    QObject::connect(
        &view_,
        &avis::workbench::ui::view_options::changed,
        &settings_,
        [this]()
        {
            settings_.update([this](avis::workbench::configuration::workbench_configuration& configuration)
                             { configuration.ui.view = view_.toggles(); });
        });
    QObject::connect(
        &connections_,
        &avis::workbench::ui::connection_model::last_used_changed,
        &settings_,
        [this]() { settings_.set_last_used(connections_.state().last_used); });
    QObject::connect(
        QCoreApplication::instance(), &QCoreApplication::aboutToQuit, &settings_, [this]() { settings_.flush(); });

    load_vehicle_proxy();
    start_simulation(demo_scene);
    start_connections(demo_scene);
}

workbench_root::~workbench_root()
{
    // The shutdown order of 12 §3.4. The simulation thread stops first, with its scene, and the frame loop's scope
    // drains next (it polls the completions itself while it waits); then the notifier goes, the shared frame rings (Qt
    // left them with the window), and the render system destroys the graphics objects in reverse and the RHI last,
    // waiting for the GPU.
    simulation_.reset();
    connection_thread_.reset(); // disconnects the World and the hosts
    local_processes_.reset(); // then the local ones end
    camera_.set_frame_loop(nullptr);
    frame_loop_.reset();
    completion_notifier_.reset();
    frame_rings_.reset();
    graphics_.reset();
    if (vehicle_proxy_)
    {
        assets_.release_all(*vehicle_proxy_);
    }
    instance = nullptr;
}

workbench_root* workbench_root::create(QQmlEngine* engine, QJSEngine* /*script_engine*/)
{
    Q_ASSERT(instance != nullptr);
    Q_ASSERT(engine->thread() == instance->thread());
    QJSEngine::setObjectOwnership(instance, QJSEngine::CppOwnership);
    return instance;
}

QString workbench_root::log_file() const
{
    return QString::fromStdWString(workbench_log::file_path().wstring());
}

void workbench_root::openLogFolder() const
{
    const std::filesystem::path folder = workbench_log::file_path().parent_path();
    if (folder.empty() || !QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(folder.wstring()))))
    {
        avis::log::get("ui")->warn("the logs folder could not be opened ({})", folder.string());
    }
}

void workbench_root::watch_window(QQuickWindow& window)
{
    // Items declared in a QML Window are QObject children of the window, and visual children of its content item
    window_ = &window;
    screenshots_.set_window(&window);
    viewport_ = window.findChild<avis::workbench::ui::viewport_item*>();
    if (viewport_ == nullptr)
    {
        avis::log::get("ui")->warn("the window has no Viewport: the renderer's frames won't be shown");
    }
    else
    {
        viewport_->set_camera_controller(&camera_);
    }

    // Emitted on the render thread, where Qt's QRhi may be read; the result goes to the GUI thread. A later
    // re-initialisation (after sceneGraphInvalidated) is ignored by start_graphics.
    QObject::connect(
        &window,
        &QQuickWindow::sceneGraphInitialized,
        this,
        [this, &window]()
        {
            std::optional<avis::workbench::ui::qt_adapter> adapter;
            if (QRhi* const rhi = window.rhi(); rhi != nullptr)
            {
                adapter = avis::workbench::ui::read_qt_adapter(*rhi);
            }
            QMetaObject::invokeMethod(this, [this, adapter]() { start_graphics(adapter); }, Qt::QueuedConnection);
        },
        Qt::DirectConnection);

    // The tick rate follows the screen's refresh rate, and drops while the window can't be seen (12 §3.4)
    const auto watch_screen = [this](QScreen* const screen)
    {
        QObject::disconnect(refresh_rate_connection_);
        if (screen != nullptr)
        {
            refresh_rate_connection_ =
                QObject::connect(screen, &QScreen::refreshRateChanged, this, [this]() { update_display(); });
        }
        update_display();
    };
    QObject::connect(&window, &QWindow::screenChanged, this, watch_screen);
    QObject::connect(&window, &QWindow::visibilityChanged, this, [this]() { update_display(); });
    window.installEventFilter(this);
    watch_screen(window.screen());
}

void workbench_root::start_graphics(const std::optional<avis::workbench::ui::qt_adapter>& adapter)
{
    const auto log = avis::log::get("ui");
    if (graphics_requested_)
    {
        if (adapter && graphics_ != nullptr && adapter->luid != graphics_->capabilities().luid)
        {
            log->warn(
                "Qt's scene graph moved to {} (LUID {}); the renderer stays on {}",
                adapter->name.toStdString(),
                luid_text(adapter->luid),
                graphics_->capabilities().adapter_name);
        }
        return;
    }
    graphics_requested_ = true;

    if (!adapter)
    {
        errors_.report_fatal(
            avis::workbench::ui::fatal_error_kind::startup,
            "Qt Quick isn't rendering with Direct3D 12, so the renderer can't share its frames with it");
        return;
    }
    log->info("Qt Quick renders on {} (LUID {})", adapter->name.toStdString(), luid_text(adapter->luid));

    // On the GUI thread, where waiting is allowed at startup (12 §10.3)
    const std::filesystem::path shader_directory =
        rendering::resolve_shader_directory(this->configuration().render, executable_directory());
    auto shaders = avis::workbench::shaders::load_renderer_shaders_now(shader_directory);
    if (!shaders)
    {
        log->error("the Workbench could not start: {}", std::format("{}", shaders.error()));
        errors_.report_fatal(avis::workbench::ui::classify_graphics_failure(shaders.error()), shaders.error().message);
        return;
    }
    log->info("loaded the renderer's shaders from {}", shader_directory.string());

    const rendering::render_system_configuration configuration{
        .adapter = adapter->luid,
        .settings = this->configuration().render,
    };
    auto created = rendering::render_system::create(configuration, std::move(*shaders));
    if (!created)
    {
        log->error("the Workbench could not start: {}", std::format("{}", created.error()));
        errors_.report_fatal(avis::workbench::ui::classify_graphics_failure(created.error()), created.error().message);
        return;
    }
    graphics_ = std::move(*created);

    // Empty until the viewport reports its pixel size and the frame loop (12.7) creates the first ring
    frame_rings_ = std::make_unique<rendering::shared_frame_rings>(
        avis::rhi::sharing{ graphics_->hardware_interface() }, avis::rhi::resources{ graphics_->hardware_interface() });
    if (viewport_ != nullptr)
    {
        viewport_->set_frame_rings(frame_rings_.get());
    }

    // GPU waits complete from the GUI event loop (12 §3.4, D-93): the frame loop's begin_frame, the ring's
    // when_reached senders, uploads and readbacks. Continuations doing real work move to the parallel scheduler.
    completion_notifier_ = std::make_unique<QWinEventNotifier>(graphics_->completion_driver().completion_event());
    QObject::connect(completion_notifier_.get(), &QWinEventNotifier::activated, this, [this]() { poll_completions(); });
    completion_notifier_->setEnabled(true);

    start_frame_loop();
}

void workbench_root::start_frame_loop()
{
    // A lost device is the fatal path (12 §7): the autosave, the dialog, then a controlled exit
    QObject::connect(
        &renderer_updates_,
        &avis::workbench::ui::renderer_bridge::fatal_error_occurred,
        this,
        [this](const QString& message)
        { errors_.report_fatal(avis::workbench::ui::fatal_error_kind::device_lost, message.toStdString()); });

    rendering::frame_loop_settings settings{ .maximum_fps = configuration().render.maximum_fps,
                                             .camera_feedback = view_feedback_ };
    frame_loop_ = std::make_unique<rendering::frame_loop>(
        *graphics_,
        *frame_rings_,
        snapshots_,
        avis::runtime::io_context(),
        renderer_updates_,
        viewport_ != nullptr ? viewport_->make_wake() : std::function<void()>{},
        std::move(settings),
        render_options_.options());

    // Above the demo scene's 25 m track, looking at its centre (Z up). The camera controller then switches to its
    // mode, follow by default, which springs from this viewpoint to the target.
    frame_loop_->set_camera(
        rendering::look_at({ -45.0f, -45.0f, 35.0f }, Eigen::Vector3f::Zero(), Eigen::Vector3f::UnitZ()));
    camera_.set_frame_loop(frame_loop_.get());
    update_display();
    frame_loop_->start();
}

avis::workbench::rendering::screenshot_metadata workbench_root::screenshot_metadata(const bool window) const
{
    // The render settings in use: the configured ones with the Render menu's changes
    rendering::render_settings settings = configuration().render;
    render_options_.apply_to(settings);
    const YAML::Node node = avis::workbench::configuration::to_yaml(settings);
    YAML::Emitter emitter;
    emitter << YAML::Flow << node;

    const avis::workbench::simulation::simulation_status& status = simulation_updates_.status();
    rendering::screenshot_metadata metadata{
        // Part A has no scenario file: the demo scene, or the empty local scene
        .scenario = demo_scene_ ? "demo" : "local",
        .step = status.step,
        .simulation_time = std::chrono::duration<double>(status.time).count(),
        .driver_id = {}, // no Driver until Part B
        .render_settings = emitter.c_str(),
    };
    if (window && frame_loop_ != nullptr)
    {
        metadata.camera_pose = rendering::screenshot_camera_text(frame_loop_->camera_state().camera());
    }
    return metadata;
}

void workbench_root::autosave_scenario()
{
    run_editor_.autosave_now();
}

void workbench_root::show_load_problems(const std::vector<avis::workbench::simulation::load_problem>& problems)
{
    const avis::simulation::run_files& run = run_editor_.files().document().files();
    std::vector<avis::network::protocol::diagnostic> world;
    std::vector<avis::simulation::diagnostic> located;
    for (const avis::workbench::simulation::load_problem& problem : problems)
    {
        // A host's problems name the host by the scenario's id (02 §5.4); anything else is the World's
        const auto host = std::ranges::find(run.hosts, problem.process, &avis::simulation::loaded_host::id);
        if (host != run.hosts.end())
        {
            const auto host_problems = avis::simulation::from_host_diagnostics(
                std::span{ &problem.diagnostic, 1 }, run, static_cast<std::size_t>(host - run.hosts.begin()));
            located.insert(located.end(), host_problems.begin(), host_problems.end());
        }
        else
        {
            world.push_back(problem.diagnostic);
        }
    }
    const auto world_problems = avis::simulation::from_world_diagnostics(world, run);
    located.insert(located.begin(), world_problems.begin(), world_problems.end());
    run_editor_.set_load_problems(located);
}

void workbench_root::removeGraphicsDevice()
{
    if constexpr (debug_build())
    {
        if (graphics_ == nullptr)
        {
            avis::log::get("ui")->warn("Debug → Remove Graphics Device: graphics haven't started");
            return;
        }
        avis::log::get("ui")->warn("Debug → Remove Graphics Device: removing the renderer's device");
        graphics_->hardware_interface().remove_device_for_testing();
    }
}

void workbench_root::showTestBanner()
{
    using banner_action = avis::workbench::ui::error_reporter::banner_action;
    const auto logged = [](const char* const name)
    { return [name]() { avis::log::get("ui")->info("the test banner's {} was clicked", name); }; };
    errors_.show_banner(
        QStringLiteral("A test banner: the Driver hasn't answered step 42 for 5 s (Debug → Show Test Banner)"),
        { banner_action{
              .id = QStringLiteral("retry"), .text = QStringLiteral("Retry Step"), .run = logged("Retry Step") },
          banner_action{ .id = QStringLiteral("reload"),
                         .text = QStringLiteral("Reload Plug-ins"),
                         .run = logged("Reload Plug-ins") },
          banner_action{ .id = QStringLiteral("stop"), .text = QStringLiteral("Stop"), .run = logged("Stop") } });
}

void workbench_root::startSimulation()
{
    if (!local_processes_used_)
    {
        post(avis::workbench::simulation::start_simulation{});
        return;
    }
    // A rebuilt or dead local process is restarted and rebound first (12 §13)
    ensure_local_processes(
        [this](const bool ok)
        {
            if (ok)
            {
                post(avis::workbench::simulation::start_simulation{});
            }
        });
}

void workbench_root::startLocalProcesses()
{
    local_processes_used_ = true;
    ensure_local_processes({});
}

std::optional<std::string> workbench_root::first_scenario_host()
{
    const avis::simulation::run_files& files = run_editor_.files().document().files();
    if (files.hosts.empty())
    {
        return std::nullopt;
    }
    return files.hosts.front().id;
}

void workbench_root::ensure_local_processes(std::function<void(bool ok)> then)
{
    if (local_processes_ == nullptr || connection_thread_ == nullptr)
    {
        avis::log::get("workbench")->warn("local processes: workbench.yaml's local_processes names no executable");
        if (then)
        {
            then(false);
        }
        return;
    }
    const std::optional<std::string> host = first_scenario_host();
    std::vector<avis::workbench::simulation::local_start> started;
    auto ensured = local_processes_->ensure(host, &started);
    if (!ensured)
    {
        avis::log::get("workbench")->error("local processes: {}", ensured.error().message);
    }
    for (const avis::workbench::simulation::local_start& start : started)
    {
        avis::log::get("workbench")
            ->info(
                "local processes: {} the {} as '{}' ({})",
                start.restarted ? "restarted" : "started",
                avis::workbench::simulation::to_string(start.role),
                start.id,
                start.reason);
    }
    if (started.empty())
    {
        if (then)
        {
            then(ensured.has_value());
        }
        return;
    }

    // Bound like scouted ones once their liveliness tokens are seen
    std::string world;
    std::string host_id;
    for (const avis::workbench::simulation::local_start& start : started)
    {
        (start.role == avis::workbench::simulation::local_role::world ? world : host_id) = start.id;
    }
    connection_thread_->bind_local(
        std::move(world),
        host_id,
        host_id,
        std::chrono::milliseconds{ 15000 },
        [this, then = std::move(then)](const bool bound)
        {
            QMetaObject::invokeMethod(
                this,
                [then, bound]()
                {
                    if (then)
                    {
                        then(bound);
                    }
                },
                Qt::QueuedConnection);
        });
}

void workbench_root::pauseSimulation()
{
    post(avis::workbench::simulation::pause_simulation{});
}

void workbench_root::resumeSimulation()
{
    post(avis::workbench::simulation::resume_simulation{});
}

void workbench_root::stepSimulation()
{
    post(avis::workbench::simulation::single_step{});
}

void workbench_root::stopSimulation()
{
    post(avis::workbench::simulation::stop_simulation{});
}

void workbench_root::setSimulationSpeed(const QString& speed)
{
    if (speed == QStringLiteral("max"))
    {
        post(avis::workbench::simulation::set_speed{ .maximum = true });
        return;
    }
    QString number = speed;
    number.remove(QLatin1Char('x'));
    bool parsed = false;
    const double scale = number.toDouble(&parsed);
    if (parsed)
    {
        post(avis::workbench::simulation::set_speed{ .scale = scale });
    }
}

void workbench_root::retryStep()
{
    post(avis::workbench::simulation::retry_step{});
}

void workbench_root::reloadRun()
{
    post(avis::workbench::simulation::reload_run{});
}

QStringList workbench_root::marker_kinds()
{
    QStringList kinds;
    for (std::size_t kind = 0; kind < avis::simulation::marker_kind_count; ++kind)
    {
        const std::string_view name = avis::simulation::to_string(static_cast<avis::simulation::marker_kind>(kind));
        kinds.append(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())));
    }
    return kinds;
}

QStringList workbench_root::pause_on() const
{
    QStringList entries;
    for (const std::string& entry : settings_.configuration().inspection.pause_on)
    {
        entries.append(QString::fromStdString(entry));
    }
    return entries;
}

void workbench_root::setPauseOn(const QString& kind, const bool paused)
{
    const std::string name = kind.toStdString();
    std::vector<std::string> entries = settings_.configuration().inspection.pause_on;
    const bool listed = std::ranges::contains(entries, name);
    if (listed == paused)
    {
        return;
    }
    if (paused)
    {
        entries.push_back(name);
    }
    else
    {
        std::erase(entries, name);
    }
    auto pauses = avis::simulation::pause_set::from_strings(entries);
    if (!pauses)
    {
        avis::log::get("ui")->warn("Pause On: {}", pauses.error());
        return;
    }
    settings_.update([&](avis::workbench::configuration::workbench_configuration& configuration)
                     { configuration.inspection.pause_on = entries; });
    post(avis::workbench::simulation::set_pause_on{ .pauses = std::move(*pauses) });
    Q_EMIT pause_on_changed();
}

void workbench_root::show_failure(const std::optional<avis::workbench::simulation::run_failure>& failure)
{
    if (failure == banner_failure_)
    {
        return;
    }
    banner_failure_ = failure;
    if (!failure)
    {
        errors_.hide_banner();
        return;
    }
    using banner_action = avis::workbench::ui::error_reporter::banner_action;
    std::vector<banner_action> actions;
    if (failure->can_retry)
    {
        actions.push_back(
            { .id = QStringLiteral("retry"), .text = QStringLiteral("Retry Step"), .run = [this] { retryStep(); } });
    }
    if (failure->can_reload)
    {
        actions.push_back(
            { .id = QStringLiteral("reload"), .text = QStringLiteral("Reload Run"), .run = [this] { reloadRun(); } });
    }
    if (failure->can_stop)
    {
        actions.push_back(
            { .id = QStringLiteral("stop"), .text = QStringLiteral("Stop"), .run = [this] { stopSimulation(); } });
    }
    errors_.show_banner(QString::fromStdString(avis::workbench::simulation::describe(*failure)), std::move(actions));
}

void workbench_root::update_display()
{
    if (frame_loop_ == nullptr || window_ == nullptr)
    {
        return;
    }
    const QScreen* const screen = window_->screen();
    const QWindow::Visibility visibility = window_->visibility();
    const bool visible = window_->isExposed() && visibility != QWindow::Minimized && visibility != QWindow::Hidden;
    frame_loop_->set_display(screen != nullptr ? static_cast<float>(screen->refreshRate()) : 0.0f, visible);
}

bool workbench_root::eventFilter(QObject* const watched, QEvent* const event)
{
    if (watched == window_ && event->type() == QEvent::Expose)
    {
        update_display();
    }
    return QObject::eventFilter(watched, event);
}

void workbench_root::poll_completions()
{
    if (graphics_ != nullptr)
    {
        graphics_->completion_driver().poll_completions();
    }
}

void workbench_root::load_vehicle_proxy()
{
    const std::filesystem::path path = find_data_file(vehicle_proxy_path);
    if (path.empty())
    {
        avis::log::get("scene")->info(
            "no vehicle proxy model ({}): vehicles are drawn as boxes", vehicle_proxy_path.string());
        return;
    }

    // At startup, on the GUI thread, where waiting is allowed; the model is small
    avis::result<avis::scene::gltf_asset_set> loaded = avis::threading::sync_wait_result(assets_.load_gltf(path));
    if (!loaded)
    {
        avis::log::get("scene")->error(
            "the vehicle proxy model {} could not be loaded: {}", path.string(), std::format("{}", loaded.error()));
        return;
    }
    avis::log::get("scene")->info(
        "loaded the vehicle proxy model {}: {} meshes, {} materials, {} textures",
        path.string(),
        loaded->meshes.size(),
        loaded->materials.size(),
        loaded->textures.size());
    vehicle_proxy_ = std::move(*loaded);
}

void workbench_root::start_connections(const bool demo_scene)
{
    avis::workbench::simulation::connection_settings settings{
        .network = configuration().network,
        .workbench_version = AVIS_WORKBENCH_VERSION,
        .last_used = configuration().ui.last_used,
        .bind_at_start = !demo_scene,
    };
    auto started = avis::workbench::simulation::connection_thread::start(
        avis::runtime::thread_pool(),
        std::move(settings),
        [this]()
        {
            QMetaObject::invokeMethod(
                this,
                [this]()
                {
                    if (connection_thread_ != nullptr)
                    {
                        connections_.set_state(connection_thread_->state());
                        run_editor_.set_connections(connection_thread_->state());
                        process_panels_.set_connections(connection_thread_->state());
                    }
                },
                Qt::QueuedConnection);
        });
    if (!started)
    {
        avis::log::get("workbench")->error("the connection thread could not start: {}", started.error());
        return;
    }
    connection_thread_ = std::move(*started);

    // The local processes (12.27), started now when workbench.yaml says so
    const auto& local = configuration().local_processes;
    const std::filesystem::path directory = executable_directory();
    if (!local.world.executable.empty() || !local.driver_host.executable.empty())
    {
        using avis::workbench::configuration::resolve_local_path;
        local_processes_ = std::make_unique<avis::workbench::simulation::local_processes>(
            avis::workbench::simulation::local_processes_settings{
                .world = { .executable = resolve_local_path(local.world.executable, directory),
                           .configuration = resolve_local_path(local.world.configuration, directory) },
                .driver_host = { .executable = resolve_local_path(local.driver_host.executable, directory),
                                 .configuration = resolve_local_path(local.driver_host.configuration, directory) } },
            avis::workbench::simulation::local_processes::callbacks{
                .line =
                    [this](const std::string& source, const bool error, std::string line)
                {
                    QMetaObject::invokeMethod(
                        &log_,
                        [this, source, error, line = std::move(line)]()
                        {
                            log_.append(
                                { avis::workbench::ui::log_record{ .time = QDateTime::currentDateTime(),
                                                                   .level = error ? avis::log_level::warn :
                                                                                    avis::log_level::info,
                                                                   .logger = QStringLiteral("output"),
                                                                   .message = QString::fromStdString(line),
                                                                   .source = QString::fromStdString(source) } });
                        },
                        Qt::QueuedConnection);
                },
                .exited =
                    [](const avis::workbench::simulation::local_role role,
                       const std::string& source,
                       const std::uint32_t code)
                {
                    avis::log::get("workbench")
                        ->error(
                            "the local {} ({}) exited with code {}: it's lost; Start restarts it",
                            avis::workbench::simulation::to_string(role),
                            source,
                            code);
                } });
        if (local.enabled && !demo_scene)
        {
            local_processes_used_ = true;
            ensure_local_processes({});
        }
    }
    connections_.set_state(connection_thread_->state());
    run_editor_.set_connections(connection_thread_->state());
    process_panels_.set_connections(connection_thread_->state());
    run_provider_.set_connections(connection_thread_.get());
}

void workbench_root::post(avis::workbench::simulation::simulation_command command)
{
    if (simulation_ != nullptr)
    {
        simulation_->post(std::move(command));
    }
}

std::shared_ptr<const avis::workbench::fonts::font_atlas> workbench_root::load_label_font() const
{
    namespace representation = avis::workbench::representation;

    // The atlas at the primary screen's scale (12.10): 2x on a high-DPI screen. A window moved to another screen
    // keeps it; the labels' size in pixels follows the window's ratio either way.
    const QScreen* const screen = QGuiApplication::primaryScreen();
    const float device_pixel_ratio = screen != nullptr ? static_cast<float>(screen->devicePixelRatio()) : 1.0f;

    // The metrics file decides where the atlas is: under the working directory, then next to the executable
    const std::filesystem::path& base = configuration().representation.labels.font;
    const std::filesystem::path metrics = find_data_file(avis::workbench::fonts::font_metrics_path(base));
    if (metrics.empty())
    {
        avis::log::get("workbench")
            ->warn("no label font ({}): labels aren't drawn", avis::workbench::fonts::font_metrics_path(base).string());
        return nullptr;
    }
    std::filesystem::path found = metrics;
    found.replace_extension();
    avis::result<avis::workbench::fonts::font_atlas> atlas =
        avis::workbench::fonts::load_font_atlas(found, device_pixel_ratio);
    if (!atlas)
    {
        avis::log::get("workbench")
            ->error("the label font could not be loaded, labels aren't drawn: {}", atlas.error());
        return nullptr;
    }
    avis::log::get("workbench")
        ->info(
            "loaded the label font {} at {}x for a device pixel ratio of {}",
            found.string(),
            atlas->scale,
            device_pixel_ratio);
    return std::make_shared<const avis::workbench::fonts::font_atlas>(std::move(*atlas));
}

void workbench_root::start_simulation(const bool demo_scene)
{
    avis::workbench::simulation::simulation_settings settings{
        .representation = configuration().representation,
        .label_font = load_label_font(),
        .demo_scene = demo_scene,
    };
    settings.view = configuration().ui.view;
    settings.view_feedback = view_feedback_;
    settings.tile_cache = avis::workbench::world_tiles::tile_cache_settings{
        .path = avis::workbench::configuration::resolve_tile_cache(configuration(), executable_directory()),
        .size_limit = static_cast<std::uint64_t>(
            static_cast<double>(configuration().tile_cache.size_limit_gib) * double{ 1u << 30 }),
    };
    // Checked when the configuration was read
    settings.pause_on = avis::simulation::pause_set::from_strings(configuration().inspection.pause_on)
                            .value_or(avis::simulation::pause_set{});
    // The run editor's open run with the bound processes (12.25)
    settings.runs = &run_provider_;
    run_provider_.set_run(
        std::make_shared<const avis::simulation::run_files>(run_editor_.files().document().files()),
        run_editor_.files().start_refusal());
    auto started = avis::workbench::simulation::simulation_thread::start(
        avis::runtime::thread_pool(), assets_, snapshots_, simulation_updates_, std::move(settings));
    if (!started)
    {
        avis::log::get("workbench")->error("the simulation thread could not start: {}", started.error());
        errors_.report_fatal(
            avis::workbench::ui::fatal_error_kind::startup,
            std::format("The simulation thread could not start: {}", started.error().message));
        return;
    }
    simulation_ = std::move(*started);
    if (demo_scene)
    {
        avis::log::get("workbench")->info("the demo scene stands in for the Driver (--demo-scene)");
    }
}
