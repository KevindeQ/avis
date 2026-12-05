#ifndef AVIS_WORKBENCH_SIMULATION_SIMULATION_THREAD_H
#define AVIS_WORKBENCH_SIMULATION_SIMULATION_THREAD_H

// The simulation thread (docs/design/12-workbench.md §4, 03 §4.2): it owns the scene and runs the tick loop. The GUI's
// presentation commands change what's shown in every clock state. Without a run, a scene source (the demo scene) may
// tick. With one (task 12.21), the simulation commands drive avis::simulation::tick_controller, whose actions go to
// the run's lockstep coordinator (lockstep_run.h), and each committed step is applied in 03 §4.3's order: the scene
// stream source by source, the shown lidar samples and object boxes, the markers, the representation, the transforms,
// the snapshot.
//
// - Start asks the run_provider for a run: its refusal is Start's, on the banner. Reload Run keeps the run: stop, then
//   start again from step 0.
// - Failures pause and fill the status's `failure` for the banner (12 §7): Retry Step after a failure, Reload Run and
//   Stop. After a fault only Reload Run and Stop. A fault between steps (a peer lost) pauses the same way.
// - Pause on marker: the committed timeline events become markers, checked against the pause set (the configured
//   one, replaced by the scenario's pause_on, and Simulation → Pause On). A step that took longer than the run's
//   long_step_notice from send to commit adds a long_step marker.
// - The run history (12.22): each committed step's signals (numeric properties, timings) and markers go to the GUI
//   (gui_sink::history_appended), which keeps the history; a start begins a new one. The World's and hosts' log records
//   go to the GUI as they come.
// - The virtual clock (03 §2) is bound on this thread: set_committed(t_k) at each commit, reset at each start.
//
// Two parts:
// - simulation_loop does the work, given the time. It's a plain object on the thread that constructed it, so tests
//   drive it on the test thread with a made-up clock.
// - simulation_thread runs a simulation_loop on a thread from a thread pool, fed by a command_queue.

#include "fonts/font_atlas.h"
#include "rendering/view_feedback.h"
#include "representation/presentation_state.h"
#include "representation/scene_representation.h"
#include "simulation/command_queue.h"
#include "simulation/demo_scene.h"
#include "simulation/gui_sink.h"
#include "simulation/lockstep_run.h"
#include "simulation/scene_applier.h"
#include "simulation/sensor_capture.h"
#include "simulation/simulation_command.h"
#include "world_tiles/tile_cache.h"

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/scene.h"
#include "avis/scene/snapshot.h"
#include "avis/simulation/pause_on_marker.h"
#include "avis/simulation/tick_controller.h"
#include "avis/simulation/time.h"
#include "avis/threading/thread_handle.h"
#include "avis/virtual_clock_state.h"

#include <Eigen/Dense>
#include <exec/async_scope.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace avis::threading
{
    class thread_pool;
} // namespace avis::threading

namespace avis::workbench::representation
{
    class scene_representation;
} // namespace avis::workbench::representation

namespace avis::workbench::simulation
{
    struct simulation_settings
    {
        representation::representation_settings representation; // workbench.yaml's `representation`
        scene::environment_settings environment; // until a scenario sets its `visualization`
        representation::lidar_view lidar; // the same section's lidar colouring
        // The View menu's toggles as the last run left them (workbench.yaml's ui.view); without them, the ones
        // presentation_state::from_settings derives
        std::optional<representation::view_toggles> view;
        std::shared_ptr<const fonts::font_atlas> label_font; // loaded at startup; null: no labels
        bool demo_scene = false; // --demo-scene: the demo scene ticks at 10 Hz
        avis::simulation::pause_set pause_on; // workbench.yaml's inspection defaults, until a scenario replaces them
        run_provider* runs = nullptr; // what Start asks for a run; none: Start is refused. Outlives the loop.
        // The main view's camera as the frames draw it, for the world tiles' LODs (12 §12); null: none
        std::shared_ptr<rendering::view_feedback> view_feedback;
        // workbench.yaml's tile_cache (12 §12); none: the world tiles are drawn as their bounds
        std::optional<world_tiles::tile_cache_settings> tile_cache;
    };

    class simulation_loop
    {
    public:
        using clock = std::chrono::steady_clock;

        // At most one presentation republish per this long (03 §4.4). The window opens at the first change, so a
        // burst of commands shorter than this gives one republish.
        static constexpr std::chrono::milliseconds republish_interval{ 16 };
        static constexpr std::chrono::milliseconds selected_interval{ 50 }; // the selected entity at up to 20 Hz
        static constexpr std::chrono::milliseconds statistics_interval{ 500 }; // 2 Hz
        static constexpr std::chrono::milliseconds view_interval{ 100 }; // the camera, for the tiles' LODs, at 10 Hz

        // The name of the group the Workbench's helpers live under (08 §4.2)
        static constexpr const char* helpers_name = representation::helpers_group_name;

        // Creates the scene with its helpers and publishes the first snapshot. Everything given must outlive the
        // loop; `representation` may be null (no meshes for the semantic components). `wake` ends the thread's wait
        // from any thread: a run calls it when the network has news.
        simulation_loop(
            scene::asset_cache& assets,
            scene::snapshot_buffer& snapshots,
            gui_sink& sink,
            const simulation_settings& settings,
            clock::time_point now,
            representation::scene_representation* representation = nullptr,
            std::function<void()> wake = {});
        ~simulation_loop(); // detaches the representation before the scene goes

        simulation_loop(const simulation_loop&) = delete;
        simulation_loop& operator=(const simulation_loop&) = delete;

        // Applies a command (12 §4.1). A presentation command marks the snapshot dirty; a simulation command goes to
        // the tick controller, and one the clock's state refuses is logged.
        void handle(const simulation_command& command, clock::time_point now);

        // Does what's due at `now`: the run's events and a due step, or a demo tick; a coalesced republish; then the
        // GUI's updates
        void update(clock::time_point now);

        // When update() has something to do next, at the latest the next statistics. Work the representation
        // deferred (next_due) counts too: a republish then shows it without a tick.
        clock::time_point next_due() const noexcept;

        // For tests, and for the thread: the scene and the state the commands set. Owned by this thread.
        scene::scene& scene() noexcept
        {
            return scene_;
        }

        const representation::presentation_state& presentation() const noexcept
        {
            return presentation_;
        }

        // Every snapshot this loop published: ticks and republishes
        std::uint64_t publishes() const noexcept
        {
            return publishes_;
        }

        avis::simulation::step_index step() const noexcept
        {
            return step_;
        }

        const avis::simulation::tick_controller& controller() const noexcept
        {
            return controller_;
        }

        // The run's markers so far, the Workbench's own host_fault and long_step included (also posted to the run
        // history)
        const std::vector<avis::simulation::marker>& markers() const noexcept
        {
            return markers_;
        }

        // What the banner shows; none without a failure
        const std::optional<run_failure>& failure() const noexcept
        {
            return failure_;
        }

        // The run Start made, until the next Start; null without one
        lockstep_run* run() noexcept
        {
            return run_.get();
        }

    private:
        // The tick sequence of 08 §9.6 with a made-up step: the demo scene writes (1), then 2–6. Step 7 (end_tick)
        // runs at the start of the next tick, so republishes in between keep this tick's world_previous.
        void run_tick(clock::time_point now);

        // Steps 4–6 without a tick: the step fields and the anchor stay (03 §4.4)
        void republish();

        // Step 4: the representation, then the selection and visibility flags
        void present();

        // Step 6
        void publish();

        // After a tick or a republish: tree changes, the follow target, the status, and a check that the selection
        // still exists
        void after_publish();

        // The clock as the simulation bar shows it. Without a run: the demo scene runs at 1×, otherwise the clock is
        // stopped.
        simulation_status status() const;
        void post_status();

        // ---- The run (12.21)

        void handle_simulation(const simulation_command& command, clock::time_point now);
        void start(clock::time_point now, bool reload);

        // Carries out the controller's actions: load or unload, a publish after a commit, a republish, a step, the
        // next wake-up. A call the controller refused is logged.
        void carry_out(result<avis::simulation::tick_actions> actions, const char* what, clock::time_point now);
        void carry_out(const avis::simulation::tick_actions& actions, clock::time_point now);

        void handle_event(lockstep_event& event, clock::time_point now);
        void loaded(load_finished& finished, clock::time_point now);
        void completed(step_completed& completed, clock::time_point now);
        void failed(const step_failed& failure, clock::time_point now);

        // 03 §4.3 steps 1–3 for a step, before the controller hears of the commit, and its run history; its markers
        std::vector<avis::simulation::marker>
            apply_result(const network::protocol::world::step_result& result, clock::time_point now);

        // The run history's names: "world" or the host's id for a stream source, and a property's signal
        std::string source_name(std::size_t source) const;

        // Debug layers (12.23): a set_debug_layers command; asking each host its known layers (a `layers` with the
        // layers it has on), after step 0 and at each pause; posting the layers the GUI hasn't heard of
        void set_layers(const set_debug_layers& command);
        void show_objects(const set_objects_shown& command);
        void show_lidar(const set_lidar_shown& command);

        // One-shot captures (12.28): the viewport's Capture, and the sensor check after each commit. Their results are
        // drawn by take_captures() on the helpers named in sensor_capture.h.
        void capture(const capture_lidar& command);
        void set_check(const set_sensor_check& command);
        void request_check();
        void spawn_capture(network::protocol::world_host::capture_request request, bool check);
        void take_captures(clock::time_point now);
        void remove_capture_helpers();

        // The run's sun from world_tiles, or the scenario's override of it, into the environment (12 §12)
        void apply_sun();
        void ask_layers();
        void report_layers(const std::string& host, const std::vector<std::string>& layers);
        std::string signal_of(const committed_signal& signal) const;

        // Steps 4–6 after the controller's commit: the step fields, the anchor, the publish
        void publish_step(avis::simulation::step_index k, const avis::simulation::time_anchor& anchor);

        // The banner's actions follow the clock's state
        void refresh_failure();

        void post_gui_updates(clock::time_point now);

        void create_helpers();

        // Destroys every streamed entity, then the helpers whose owner went with them
        void reset();

        void select(scene::object_id id);

        // The selected flag on the selected entity and the helpers that represent it, cleared on the ones before
        void apply_selection_flags();

        // visibility on every entity from its toggles, its category and its debug layer; helpers follow their owner
        void apply_visibility();

        void mark_dirty(clock::time_point now) noexcept;

        // Debug check: the calling thread is the one that constructed the loop
        bool check_thread(const char* operation) const noexcept;

        scene::snapshot_buffer& snapshots_;
        gui_sink& sink_;
        representation::scene_representation* representation_;
        std::thread::id owner_thread_;

        scene::scene scene_;
        representation::presentation_state presentation_;
        std::optional<demo_scene> demo_;

        // The step fields every publish carries; only a tick changes them
        avis::simulation::step_index step_ = 0;
        avis::simulation::simulation_duration time_previous_{ 0 };
        avis::simulation::simulation_duration time_current_{ 0 };
        avis::simulation::time_anchor anchor_;
        std::uint64_t publishes_ = 0;
        bool tick_open_ = false; // a tick published and its end_tick hasn't run yet

        // Republishes (03 §4.4)
        bool dirty_ = false;
        clock::time_point dirty_since_{};
        clock::time_point last_republish_{};

        // The demo scene's next tick
        clock::time_point next_tick_{};

        // Selection: the entities whose flag is set, and the 20 Hz updates
        std::vector<scene::entity> flagged_;
        bool selected_pending_ = false; // the selection or its entity changed since the last post
        clock::time_point last_selected_post_{};
        bool selected_posted_ = false; // a selected_entity_changed has been sent since startup

        // Visibility is recomputed after a structural change or a visibility command
        bool visibility_dirty_ = true;
        std::uint64_t visibility_version_ = 0;

        clock::time_point next_statistics_{};

        // The follow target as last posted, with the extent it had
        bool follow_posted_ = false;
        scene::object_id follow_id_ = 0;
        std::optional<Eigen::Vector3f> follow_extent_;
        scene::object_id follow_pose_instance_ = 0;

        // The status as last posted
        std::optional<simulation_status> status_posted_;

        // The run (12.21)
        run_provider* runs_ = nullptr;
        std::function<void()> wake_;
        avis::simulation::tick_controller controller_;
        avis::simulation::pause_set configured_pauses_;
        std::unique_ptr<lockstep_run> run_;
        scene_applier applier_;
        avis::virtual_clock_state virtual_clock_;
        std::optional<clock::time_point> wake_at_; // the controller's next due step or republish
        std::optional<run_failure> failure_;
        bool faulted_between_steps_ = false; // a peer lost with no step in flight: only reload or stop
        std::vector<avis::simulation::marker> markers_;
        std::vector<run_host> hosts_; // from the World's load reply
        std::optional<clock::time_point> step_sent_; // when the step in flight was sent: long steps
        std::vector<process_state> processes_;
        std::string long_step_;
        // Each host's debug layers the GUI knows of this run (12.23)
        std::unordered_map<std::string, std::unordered_set<std::string>> layers_reported_;

        // The camera the world tiles' LODs follow (12.24)
        std::shared_ptr<rendering::view_feedback> view_feedback_;
        std::uint64_t view_seen_ = 0;
        clock::time_point next_view_check_{};
        std::optional<network::protocol::sun> run_sun_; // the last world_tiles'

        // One-shot captures (12.28). The completions put their results in the inbox, which they share, and wake the
        // loop; a run start makes those in flight stale (the generation).
        struct finished_capture
        {
            bool check = false;
            std::uint64_t generation = 0;
            result<capture_result> outcome;
        };
        struct capture_inbox
        {
            std::mutex mutex;
            std::vector<finished_capture> finished;
        };
        std::shared_ptr<capture_inbox> captures_ = std::make_shared<capture_inbox>();
        std::uint64_t capture_generation_ = 0;
        std::optional<set_sensor_check> sensor_check_;
        bool check_in_flight_ = false;
        scene::entity capture_helper_ = entt::null;
        scene::entity check_helper_ = entt::null;
        exec::async_scope capture_scope_; // last: stopped and drained first
    };

    // Runs a simulation_loop on a thread from a thread pool (an application thread, 01 §4.1). Commands from any thread
    // go through post(); the loop sleeps until a command or the next due time.
    class simulation_thread
    {
    public:
        // Starts the thread. Fails when the pool has no room. The loop and its scene are created on the new thread;
        // the asset cache, the snapshot buffer and the sink must outlive this object.
        static result<std::unique_ptr<simulation_thread>> start(
            threading::thread_pool& pool,
            scene::asset_cache& assets,
            scene::snapshot_buffer& snapshots,
            gui_sink& sink,
            simulation_settings settings);

        ~simulation_thread(); // stops the loop and joins the thread

        simulation_thread(const simulation_thread&) = delete;
        simulation_thread& operator=(const simulation_thread&) = delete;

        // Any thread
        void post(simulation_command command);

    private:
        simulation_thread() = default;

        command_queue<simulation_command> commands_;
        threading::thread_handle thread_;
    };
} // namespace avis::workbench::simulation

#endif
