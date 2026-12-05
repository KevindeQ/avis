#ifndef AVIS_WORKBENCH_WORKBENCH_ROOT_H
#define AVIS_WORKBENCH_WORKBENCH_ROOT_H

#include "configuration/workbench_configuration.h"
#include "simulation/connection_thread.h"
#include "simulation/local_processes.h"
#include "simulation/open_run_provider.h"
#include "simulation/simulation_thread.h"
#include "ui/camera_controller.h"
#include "ui/configuration_store.h"
#include "ui/connection_model.h"
#include "ui/error_reporter.h"
#include "ui/inspector_model.h"
#include "ui/layer_model.h"
#include "ui/log_model.h"
#include "ui/process_panels.h"
#include "ui/render_debug_model.h"
#include "ui/render_options_model.h"
#include "ui/renderer_bridge.h"
#include "ui/run_editor_model.h"
#include "ui/scene_tree_model.h"
#include "ui/screenshot_controller.h"
#include "ui/selection_model.h"
#include "ui/signal_plot_model.h"
#include "ui/simulation_bridge.h"
#include "ui/simulation_status_model.h"
#include "ui/statistics_model.h"
#include "ui/timeline_model.h"
#include "ui/view_options.h"

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/gltf.h"
#include "avis/scene/snapshot.h"

#include <QObject>
#include <QPointer>
#include <qqmlintegration.h>
#include <QQuickWindow>
#include <QString>

#include <filesystem>
#include <memory>
#include <optional>

class QJSEngine;
class QQmlEngine;
class QWinEventNotifier;

namespace avis::workbench::rendering
{
    class frame_loop;
    class render_system;
    class shared_frame_rings;
} // namespace avis::workbench::rendering

namespace avis::workbench::ui
{
    struct qt_adapter;
    class viewport_item;
} // namespace avis::workbench::ui

// The application controller (12 §2). main() creates the one instance on the GUI thread, before the QML engine, and
// QML reaches it as the WorkbenchRoot singleton. It owns, in this order: the configuration, the asset cache, the
// snapshot buffer and the simulation thread (which owns the scene, 12.6). The graphics objects
// (rendering::render_system, the RHI's only holder), the shared frame rings, the completion notifier and the frame loop
// (12.7) follow once Qt's adapter is known (12 §3.2).
class workbench_root : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(WorkbenchRoot)
    QML_SINGLETON

    // The fatal errors and the banner over the viewport (12 §7, 12.16): `fatal`, `bannerShown`, `bannerMessage`,
    // `bannerActions`, triggerBannerAction()
    Q_PROPERTY(QObject* errors READ errors CONSTANT)
    // workbench.yaml as it's kept up to date (12 §8): `recentFiles`, clearRecentFiles()
    Q_PROPERTY(QObject* settings READ settings CONSTANT)
    // A debug build: the Debug menu (Remove Graphics Device, Show Test Banner) is there
    Q_PROPERTY(bool debugBuild READ debug_build CONSTANT)
    // The log file the dialogs name (log_location.h)
    Q_PROPERTY(QString logFile READ log_file CONSTANT)
    // The viewport's camera (12 §5): `following`, frame_selection()
    Q_PROPERTY(QObject* camera READ camera CONSTANT)
    // The one selected entity (12 §6): `selectedId`, `hasSelection`, select(), clear()
    Q_PROPERTY(QObject* selection READ selection CONSTANT)
    // The View menu's toggles and Simulation → Reset
    Q_PROPERTY(QObject* view READ view CONSTANT)
    // The Log panel: the records, with the panel's filters (`minimumLevel`, `logger`, `text`), and the loggers seen
    Q_PROPERTY(QObject* log READ log_records CONSTANT)
    Q_PROPERTY(QObject* logFilter READ log_filter CONSTANT)
    // The simulation bar: time, step, effective speed, the Driver's status
    Q_PROPERTY(QObject* simulationStatus READ simulation_status CONSTANT)
    // The Connect dialog (12 §6.2): the Worlds and hosts found, what's bound, refresh(), connectTo()
    Q_PROPERTY(QObject* connections READ connections CONSTANT)
    // The scene tree (12.14): the entities, and the panel's search over them (`text`, indexOf())
    Q_PROPERTY(QObject* sceneTree READ scene_tree CONSTANT)
    Q_PROPERTY(QObject* sceneTreeFilter READ scene_tree_filter CONSTANT)
    // The inspector: the selected entity's rows, `entityName`, `stale`
    Q_PROPERTY(QObject* inspector READ inspector CONSTANT)
    // The statistics overlay's text: `scene`, `representation`, `gpu`
    Q_PROPERTY(QObject* statistics READ statistics CONSTANT)
    // The Render Debug panel (12.15): passes, resources, memory, the debug blit's selection, the pixel inspector
    Q_PROPERTY(QObject* renderDebug READ render_debug CONSTANT)
    // The Render menu's AO, TAA, shadows, tonemapper and exposure
    Q_PROPERTY(QObject* renderOptions READ render_options CONSTANT)
    // File -> Screenshot (12 §6.3) and its toasts
    Q_PROPERTY(QObject* screenshots READ screenshots CONSTANT)
    // Simulation → Pause On (03 §5.3): the marker kinds that can pause a run, and the ones that do (workbench.yaml's
    // inspection.pause_on)
    Q_PROPERTY(QStringList markerKinds READ marker_kinds CONSTANT)
    // The run history (12 §11.3, §11.4): the timeline strip's markers, and the Plots tab
    Q_PROPERTY(QObject* timeline READ timeline CONSTANT)
    Q_PROPERTY(QObject* plots READ plots CONSTANT)
    Q_PROPERTY(QStringList pauseOn READ pause_on NOTIFY pause_on_changed)
    // Each host's debug layers (12 §11.2), as View → Debug Layers toggles them
    Q_PROPERTY(QObject* layers READ layers CONSTANT)
    // The run editor (12.25): the open run's tabs and rows, the File and Edit commands, and the problems list
    Q_PROPERTY(QObject* runEditor READ run_editor CONSTANT)
    Q_PROPERTY(QObject* problems READ problems CONSTANT)
    // The World and host panels (12.26): world, hosts
    Q_PROPERTY(QObject* processPanels READ process_panels CONSTANT)

public:
    // `configuration_path` is where the configuration is written back, on change and on exit (12 §8). With
    // `demo_scene` (--demo-scene), the demo scene stands in for the Driver (12.6).
    workbench_root(
        avis::workbench::configuration::workbench_configuration configuration,
        std::filesystem::path configuration_path,
        bool demo_scene);
    ~workbench_root() override; // the shutdown order of 12 §3.4

    workbench_root(const workbench_root&) = delete;
    workbench_root& operator=(const workbench_root&) = delete;

    // The QML singleton: the instance main() created. The engine doesn't own it.
    static workbench_root* create(QQmlEngine* engine, QJSEngine* script_engine);

    QObject* errors() noexcept
    {
        return &errors_;
    }

    QObject* settings() noexcept
    {
        return &settings_;
    }

    static constexpr bool debug_build() noexcept
    {
#ifdef NDEBUG
        return false;
#else
        return true;
#endif
    }

    QString log_file() const;

    // Debug → Remove Graphics Device (debug builds): forces the device-lost path (12 §7) with
    // rhi::render_hardware_interface::remove_device_for_testing. Does nothing in a release build or without graphics.
    Q_INVOKABLE void removeGraphicsDevice();

    // Debug → Show Test Banner (debug builds): the banner Part B's lockstep failures use, with actions that log
    Q_INVOKABLE void showTestBanner();

    // The banner for a failed run (12 §7), with the actions the failure allows; hidden without one
    void show_failure(const std::optional<avis::workbench::simulation::run_failure>& failure);

    // Help → Open logs folder: the log file's folder in the file manager
    Q_INVOKABLE void openLogFolder() const;

    // The simulation bar and the Simulation menu (12 §6, 03 §3): commands for the tick loop. One the clock's state
    // refuses is logged by the simulation thread.
    // Before the start, the local processes (12 §13) are started or restarted as needed and rebound
    Q_INVOKABLE void startSimulation();
    // Simulation → Start Local Processes (12 §13): starts the World and the Driver Host that aren't running, and binds
    // them
    Q_INVOKABLE void startLocalProcesses();
    Q_INVOKABLE void pauseSimulation();
    Q_INVOKABLE void resumeSimulation();
    Q_INVOKABLE void stepSimulation();
    Q_INVOKABLE void stopSimulation();
    // "0.1x" to "10x", or "max"
    Q_INVOKABLE void setSimulationSpeed(const QString& speed);
    // The banner's actions (12 §7)
    Q_INVOKABLE void retryStep();
    Q_INVOKABLE void reloadRun();

    // Simulation → Pause On: a marker kind on or off, kept in workbench.yaml and sent to the run
    Q_INVOKABLE void setPauseOn(const QString& kind, bool paused);

    static QStringList marker_kinds();
    QStringList pause_on() const;

    // Starts graphics on Qt's adapter once the window's scene graph is initialised (12 §3.2 steps 2 and 3), and gives
    // the window's Viewport the shared frame rings then (step 4). Call once, on the GUI thread, right after the QML
    // engine created the window, before the event loop shows it.
    void watch_window(QQuickWindow& window);

Q_SIGNALS:
    void pause_on_changed();

public:
    // Any thread: a command for the simulation thread (12 §4.1); dropped when the thread couldn't start
    void post(avis::workbench::simulation::simulation_command command);

    // What the simulation thread sends the GUI: the scene tree's changes, the selected entity, statistics, the follow
    // target
    avis::workbench::ui::simulation_bridge& simulation_updates() noexcept
    {
        return simulation_updates_;
    }

    // What the frame loop sends the GUI: debug information, picks, inspections, screenshots
    avis::workbench::ui::renderer_bridge& renderer_updates() noexcept
    {
        return renderer_updates_;
    }

    QObject* camera() noexcept
    {
        return &camera_;
    }

    QObject* selection() noexcept
    {
        return &selection_;
    }

    QObject* view() noexcept
    {
        return &view_;
    }

    QObject* timeline() noexcept
    {
        return &timeline_;
    }

    QObject* plots() noexcept
    {
        return &plots_;
    }

    QObject* layers() noexcept
    {
        return &layers_;
    }

    QObject* run_editor() noexcept
    {
        return &run_editor_;
    }

    QObject* problems() noexcept
    {
        return run_editor_.problems();
    }

    QObject* process_panels() noexcept
    {
        return &process_panels_;
    }

    QObject* log_records() noexcept
    {
        return &log_;
    }

    QObject* log_filter() noexcept
    {
        return &log_filter_;
    }

    QObject* simulation_status() noexcept
    {
        return &simulation_status_;
    }

    QObject* connections() noexcept
    {
        return &connections_;
    }

    QObject* scene_tree() noexcept
    {
        return &scene_tree_;
    }

    QObject* scene_tree_filter() noexcept
    {
        return &scene_tree_filter_;
    }

    QObject* inspector() noexcept
    {
        return &inspector_;
    }

    QObject* statistics() noexcept
    {
        return &statistics_;
    }

    QObject* render_debug() noexcept
    {
        return &render_debug_;
    }

    QObject* render_options() noexcept
    {
        return &render_options_;
    }

    QObject* screenshots() noexcept
    {
        return &screenshots_;
    }

    // GUI → renderer (12 §4): null until graphics started, and when they couldn't
    avis::workbench::rendering::frame_loop* frames() noexcept
    {
        return frame_loop_.get();
    }

protected:
    // The window's Expose events: an occluded window ticks at the hidden rate (12 §3.4)
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // Loads data/assets/vehicle_proxy.glb when it exists (08 §5.1); the representation task adds the file
    void load_vehicle_proxy();

    // The label font atlas at the screen's scale, or null (logged) when it's missing or broken
    std::shared_ptr<const avis::workbench::fonts::font_atlas> load_label_font() const;

    // On the GUI thread, with what read_qt_adapter found on the render thread: creates the render system on Qt's
    // adapter, the shared frame rings, then the completion notifier. A failure is a fatal error (12 §7).
    void start_graphics(const std::optional<avis::workbench::ui::qt_adapter>& adapter);

    // The autosave hook before a fatal error closes the Workbench (12 §7): the run editor's dirty files
    void autosave_scenario();

    // The World's and hosts' load diagnostics, located in the open run, for the problems list
    void show_load_problems(const std::vector<avis::workbench::simulation::load_problem>& problems);

    // workbench.yaml as loaded, with the UI's changes
    const avis::workbench::configuration::workbench_configuration& configuration() const noexcept
    {
        return settings_.configuration();
    }

    // Runs the RHI's housekeeping when its completion event fires (12 §3.4, D-93)
    void poll_completions();

    // Starts the simulation thread on the runtime's thread pool; a failure is a fatal error
    void start_simulation(bool demo_scene);

    // Starts the connection thread on the runtime's thread pool: the last used World is looked for in the background,
    // unless the demo scene stands in for one. A failure is logged, and nothing can be connected then.
    void start_connections(bool demo_scene);
    // Starts or restarts the local processes as needed (12.27) and binds what started; `then` runs on the GUI thread
    // once they're bound (or at once when nothing started), with whether that went well
    void ensure_local_processes(std::function<void(bool ok)> then);
    std::optional<std::string> first_scenario_host();

    // After start_graphics: the frame chain that renders into the rings (12 §3.4), with a default camera until the
    // camera controller (12.12)
    void start_frame_loop();

    // Tells the frame loop the window's refresh rate and whether it can be seen
    void update_display();

    // What a screenshot records (11 §12.1): the scenario, the step and time, the Driver, the render settings in use,
    // and for a window screenshot the camera
    avis::workbench::rendering::screenshot_metadata screenshot_metadata(bool window) const;

    // The Log panel's records, first so it's the last to go: it's added to the loggers when the controller is
    // created, and removed when it's destroyed
    avis::workbench::ui::log_model log_;
    avis::workbench::ui::log_filter_model log_filter_;

    // The fatal errors and the banner, before anything that reports one
    avis::workbench::ui::error_reporter errors_;

    // workbench.yaml, as loaded (12.1) and changed by the UI, written back on change and on exit (12 §8)
    avis::workbench::ui::configuration_store settings_;

    // Declared before the simulation thread, whose scene releases its assets on destruction. glTF loads read through
    // the runtime's IO context: main() creates the runtime before this controller, and destroys it after.
    avis::scene::asset_cache assets_;

    // One reference to each asset of the proxy model, when it was loaded
    std::optional<avis::scene::gltf_asset_set> vehicle_proxy_;

    // The scene's snapshots. Declared before the renderer, which reads one only while it renders.
    avis::scene::snapshot_buffer snapshots_;

    // Where the simulation thread's updates arrive on the GUI thread; outlives the thread
    avis::workbench::ui::simulation_bridge simulation_updates_;

    // The main view's camera, from the frame loop to the simulation thread (the world tiles' LODs, 12 §12)
    std::shared_ptr<avis::workbench::rendering::view_feedback> view_feedback_ =
        std::make_shared<avis::workbench::rendering::view_feedback>();

    // The GUI's side of the presentation state (12 §6): the selection, the View menu, the simulation bar, the scene
    // tree (after the View menu, whose category trails it reads), the inspector and the statistics overlay. They post
    // to the simulation thread, which drops what arrives once it's gone.
    avis::workbench::ui::selection_model selection_;
    avis::workbench::ui::view_options view_;
    avis::workbench::ui::simulation_status_model simulation_status_;
    avis::workbench::ui::scene_tree_model scene_tree_;
    avis::workbench::ui::scene_tree_filter_model scene_tree_filter_;
    avis::workbench::ui::inspector_model inspector_;
    avis::workbench::ui::statistics_model statistics_;

    // The run so far (12.22): the simulation thread posts each committed step; the timeline and the plots read it
    avis::workbench::simulation::run_history history_;
    avis::workbench::ui::timeline_model timeline_;
    avis::workbench::ui::signal_plot_model plots_;

    // The hosts' debug layers (12.23)
    avis::workbench::ui::layer_model layers_;

    // The World panel and the host panels (12.26)
    avis::workbench::ui::process_panels process_panels_;

    // The open run (12.25), and what Start asks for a run: the run with the bound processes. The provider outlives the
    // simulation thread.
    avis::workbench::ui::run_editor_model run_editor_;
    avis::workbench::simulation::open_run_provider run_provider_;

    // Owns the scene (12.6). Stopped first at shutdown (12 §3.4). Null when it couldn't start.
    std::unique_ptr<avis::workbench::simulation::simulation_thread> simulation_;
    // The failure the banner shows (12 §7), as the status last gave it
    std::optional<avis::workbench::simulation::run_failure> banner_failure_;

    // The World and the hosts (12.18): the Connect dialog's data, and the thread that talks to them. The thread is
    // stopped right after the simulation; null when it couldn't start.
    avis::workbench::ui::connection_model connections_;
    // The local World and Driver Host (12.27): stopped after the connection thread's disconnect. Used once started
    // (at startup when `local_processes.enabled`, or from the menu).
    std::unique_ptr<avis::workbench::simulation::local_processes> local_processes_;
    bool local_processes_used_ = false;
    std::unique_ptr<avis::workbench::simulation::connection_thread> connection_thread_;

    bool graphics_requested_ = false; // the window's first sceneGraphInitialized arrived

    // Null until Qt's adapter is known, and when graphics couldn't start (errors_ has why)
    std::unique_ptr<avis::workbench::rendering::render_system> graphics_;

    // The rings that carry frames to the viewport (12 §3.3), with graphics_; the frame loop (12.7) writes them. The
    // window, and with it the viewport's renderer on Qt's render thread, is gone before they're destroyed: main()'s QML
    // engine is destroyed before this controller.
    std::unique_ptr<avis::workbench::rendering::shared_frame_rings> frame_rings_;

    // The window's Viewport, found by watch_window; null when the QML has none
    QPointer<avis::workbench::ui::viewport_item> viewport_;

    // The window watch_window was given, for the display state
    QPointer<QQuickWindow> window_;
    QMetaObject::Connection refresh_rate_connection_;

    // Where the frame loop's results arrive on the GUI thread; outlives the loop
    avis::workbench::ui::renderer_bridge renderer_updates_;

    // The viewport's input → the frame loop's camera rig, and picks → the selection (12.12); given the loop once it
    // exists
    avis::workbench::ui::camera_controller camera_;

    // The Render Debug panel, the Render menu and the screenshots (12.15): they send to the frame loop while it
    // exists. The screenshots wait for their window captures' writes when they're destroyed.
    avis::workbench::ui::render_debug_model render_debug_;
    avis::workbench::ui::render_options_model render_options_;
    avis::workbench::ui::screenshot_controller screenshots_;
    bool demo_scene_ = false; // the screenshots' scenario name

    // In the GUI event loop, on the RHI's completion event; destroyed before graphics_
    std::unique_ptr<QWinEventNotifier> completion_notifier_;

    // The frame chain (12 §3.4); stopped before the notifier, the rings and graphics_. Null without graphics.
    std::unique_ptr<avis::workbench::rendering::frame_loop> frame_loop_;
};

#endif
