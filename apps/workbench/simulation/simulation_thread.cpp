#include "simulation/simulation_thread.h"

#include "representation/representation_system.h"
#include "representation/scene_representation.h"
#include "simulation/scene_applier.h"

#include "avis/detail/check.h"
#include "avis/log.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/components/spatial.h"
#include "avis/scene/components/vehicle.h"
#include "avis/threading/thread_pool.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <type_traits>
#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        using namespace avis::scene::components;
        using scene::entity;

        constexpr const char* logger_name = "workbench";

        // The Driver's extent of an entity (08 §3.1, transform_update.extent); none without a display shape
        std::optional<Eigen::Vector3f> extent_of(const scene::scene& world, const entity target)
        {
            const display_shape* shape = world.registry().try_get<display_shape>(target);
            return shape != nullptr ? std::optional{ shape->extent } : std::nullopt;
        }

        const char* command_name(const simulation_command& command) noexcept
        {
            constexpr const char* names[] = { "start",     "pause",      "resume",     "single step", "stop",
                                              "set speed", "retry step", "reload run", "pause on" };
            return command.index() < std::size(names) ? names[command.index()] : "presentation";
        }

        // The timeline event kinds of 02 §6.8 are the marker kinds' first eleven, in the same order
        avis::simulation::marker
            marker_of(const network::protocol::timeline_event_entry& event, const avis::simulation::step_index step)
        {
            static_assert(
                static_cast<std::size_t>(network::protocol::timeline_event_kind::model_event) ==
                static_cast<std::size_t>(avis::simulation::marker_kind::model_event));
            return { .kind = static_cast<avis::simulation::marker_kind>(event.kind),
                     .host_id = event.host_id,
                     .name = event.name,
                     .message = event.message,
                     .step = step };
        }

        clock_state gui_state(const avis::simulation::clock_state state) noexcept
        {
            switch (state)
            {
            case avis::simulation::clock_state::stopped:
                return clock_state::stopped;
            case avis::simulation::clock_state::loading:
                return clock_state::loading;
            case avis::simulation::clock_state::running:
                return clock_state::running;
            case avis::simulation::clock_state::paused:
                return clock_state::paused;
            }
            return clock_state::stopped;
        }

        // The load's problems, a line each, after its message
        std::string load_message(const load_finished& finished)
        {
            std::string text = finished.message;
            for (const load_problem& problem : finished.problems)
            {
                if (problem.diagnostic.severity == network::protocol::severity::error)
                {
                    text += std::format(
                        "\n{}: {}{}",
                        problem.process,
                        problem.diagnostic.path.empty() ? "" : problem.diagnostic.path + ": ",
                        problem.diagnostic.message);
                }
            }
            return text;
        }
    } // namespace

    // ---- simulation_loop ----

    simulation_loop::simulation_loop(
        scene::asset_cache& assets,
        scene::snapshot_buffer& snapshots,
        gui_sink& sink,
        const simulation_settings& settings,
        const clock::time_point now,
        representation::scene_representation* const representation,
        std::function<void()> wake) :
        snapshots_{ snapshots },
        sink_{ sink },
        representation_{ representation },
        owner_thread_{ std::this_thread::get_id() },
        scene_{ assets },
        presentation_{ representation::presentation_state::from_settings(
            settings.representation, settings.environment) },
        runs_{ settings.runs },
        wake_{ std::move(wake) },
        controller_{ settings.pause_on },
        configured_pauses_{ settings.pause_on }
    {
        avis::simulation::simulation_clock::bind_state(virtual_clock_);
        presentation_.lidar = settings.lidar;
        view_feedback_ = settings.view_feedback;
        if (representation_ != nullptr)
        {
            // Missing world tiles come from the run's World; while stopped, from the last run's (12 §12)
            representation_->set_tile_fetch(
                [this](const std::uint64_t tile_id, const std::uint8_t lod, const std::uint64_t hash)
                    -> any_sender_of<network::protocol::world::asset_reply>
                {
                    if (!run_)
                    {
                        return stdexec::just_error(
                            make_error(generic_error_kind::logic_error, "there's no run to ask for world tiles"));
                    }
                    return run_->fetch_tile(tile_id, lod, hash);
                });
        }
        if (settings.view)
        {
            presentation_.apply(*settings.view);
        }
        scene_.set_environment(presentation_.environment);
        anchor_ = { .t_base = avis::simulation::simulation_duration{ 0 }, .wall_base = now, .rate = 0.0 };
        if (settings.demo_scene)
        {
            demo_.emplace();
            next_tick_ = now;
        }
        next_statistics_ = now;

        create_helpers();
        republish();
    }

    simulation_loop::~simulation_loop()
    {
        avis::simulation::simulation_clock::unbind_state();
        if (representation_ != nullptr)
        {
            representation_->set_tile_fetch({}); // it called this loop's run
        }
        capture_scope_.request_stop(); // the captures use the run's World
        stdexec::sync_wait(capture_scope_.on_empty());
        run_.reset(); // stops what's in flight before the scene goes
        if (representation_ != nullptr)
        {
            representation_->detach(scene_);
        }
    }

    void simulation_loop::handle(const simulation_command& command, const clock::time_point now)
    {
        if (!check_thread("handle"))
        {
            return;
        }
        if (is_simulation_command(command))
        {
            handle_simulation(command, now);
            post_status();
            return;
        }

        std::visit(
            [&]<typename Command>(const Command& value)
            {
                if constexpr (std::is_same_v<Command, select_entity>)
                {
                    select(value.id);
                }
                else if constexpr (std::is_same_v<Command, clear_selection>)
                {
                    select(0);
                }
                else if constexpr (std::is_same_v<Command, set_entity_visibility>)
                {
                    presentation_.entity_visible[value.id] = value.visible;
                    visibility_dirty_ = true;
                }
                else if constexpr (std::is_same_v<Command, set_category_visibility>)
                {
                    presentation_.category_visible[static_cast<std::size_t>(value.category)] = value.visible;
                    visibility_dirty_ = true;
                }
                else if constexpr (std::is_same_v<Command, set_helper_visibility>)
                {
                    (value.helper == representation::helper_kind::grid ? presentation_.grid :
                                                                         presentation_.axes_gizmo) = value.visible;
                }
                else if constexpr (std::is_same_v<Command, set_representation_settings>)
                {
                    presentation_.representation = value.settings;
                }
                else if constexpr (std::is_same_v<Command, set_category_labels>)
                {
                    presentation_.labels[static_cast<std::size_t>(value.category)] = value.enabled;
                }
                else if constexpr (std::is_same_v<Command, set_category_trails>)
                {
                    presentation_.trails[static_cast<std::size_t>(value.category)] = value.enabled;
                }
                else if constexpr (std::is_same_v<Command, set_entity_trail>)
                {
                    presentation_.entity_trails[value.id] = value.enabled;
                }
                else if constexpr (std::is_same_v<Command, set_staleness>)
                {
                    presentation_.stale = value.enabled;
                }
                else if constexpr (std::is_same_v<Command, set_visualization>)
                {
                    presentation_.environment = value.environment;
                    apply_sun(); // the run's sun, when it has one
                }
                else if constexpr (std::is_same_v<Command, reset_scene>)
                {
                    reset();
                }
                else if constexpr (std::is_same_v<Command, set_lidar_view>)
                {
                    presentation_.lidar = value.view;
                }
                else if constexpr (std::is_same_v<Command, set_debug_layers>)
                {
                    set_layers(value);
                }
                else if constexpr (std::is_same_v<Command, set_objects_shown>)
                {
                    show_objects(value);
                }
                else if constexpr (std::is_same_v<Command, set_world_tile_view>)
                {
                    presentation_.world_tiles = value.view;
                }
                else if constexpr (std::is_same_v<Command, set_lidar_shown>)
                {
                    show_lidar(value);
                }
                else if constexpr (std::is_same_v<Command, capture_lidar>)
                {
                    capture(value);
                }
                else if constexpr (std::is_same_v<Command, set_sensor_check>)
                {
                    set_check(value);
                }
                // The simulation commands returned above
            },
            command);
        mark_dirty(now);
    }

    void simulation_loop::update(const clock::time_point now)
    {
        if (!check_thread("update"))
        {
            return;
        }

        if (run_)
        {
            for (lockstep_event& event : run_->update(now))
            {
                handle_event(event, now);
            }
            carry_out(controller_.update(now), now);
            processes_ = run_->statuses(now);
            long_step_ = run_->long_step_text(now);
            if (std::vector<remote_log> logs = run_->take_logs(); !logs.empty())
            {
                sink_.logs_received(std::move(logs));
            }
            if (std::vector<remote_telemetry> telemetry = run_->take_telemetry(); !telemetry.empty())
            {
                sink_.telemetry_received(std::move(telemetry));
            }
        }
        take_captures(now);

        // One tick per call at most: a late loop skips ticks instead of catching up in a burst (03 §4.2)
        if (demo_ && !run_ && now >= next_tick_)
        {
            run_tick(now);
            next_tick_ += demo_scene::tick_interval;
            if (next_tick_ <= now)
            {
                next_tick_ = now + demo_scene::tick_interval;
            }
        }

        // The camera moved: a republish when a world tile wants another LOD
        if (view_feedback_ && now >= next_view_check_)
        {
            next_view_check_ = now + view_interval;
            if (const std::optional<rendering::view_point> view = view_feedback_->take_if_changed(view_seen_))
            {
                presentation_.view = *view;
                if (representation_ != nullptr && representation_->view_changed(scene_, presentation_))
                {
                    mark_dirty(now);
                }
            }
        }

        // The representation's deferred work (a throttled label text) is due: republish at once
        if (const auto due = representation_ != nullptr ? representation_->next_due() : std::nullopt;
            due && now >= *due && !dirty_)
        {
            dirty_ = true;
            dirty_since_ = now - republish_interval;
        }

        if (dirty_ && now >= dirty_since_ + republish_interval)
        {
            republish();
        }

        post_gui_updates(now);
        post_status();
    }

    simulation_loop::clock::time_point simulation_loop::next_due() const noexcept
    {
        clock::time_point due = next_statistics_;
        if (demo_ && !run_)
        {
            due = std::min(due, next_tick_);
        }
        if (wake_at_)
        {
            due = std::min(due, *wake_at_);
        }
        if (const auto run_due = run_ ? run_->next_due() : std::nullopt)
        {
            due = std::min(due, *run_due);
        }
        if (dirty_)
        {
            due = std::min(due, dirty_since_ + republish_interval);
        }
        if (selected_pending_)
        {
            due = std::min(due, last_selected_post_ + selected_interval);
        }
        if (view_feedback_)
        {
            due = std::min(due, next_view_check_);
        }
        if (const auto deferred = representation_ != nullptr ? representation_->next_due() : std::nullopt)
        {
            due = std::min(due, *deferred);
        }
        return due;
    }

    void simulation_loop::run_tick(const clock::time_point now)
    {
        // Step 7 of the last tick, deferred to here: end_tick sets previous_world = world, so running it right after
        // the publish would give a republish between two ticks world_previous = world_current (03 §4.4)
        if (tick_open_)
        {
            scene_.end_tick();
            tick_open_ = false;
        }

        ++step_;
        const avis::simulation::simulation_duration time =
            avis::simulation::time_of_step(step_, demo_scene::tick_interval);

        demo_->tick(scene_, step_, time); // 1: the scene source's messages
        scene_.update_world_transforms(); // 2
        scene_.update_trails(time); // 3

        // The anchor of a step committed while running (03 §5.2), at the requested speed of 1
        time_previous_ = avis::simulation::time_of_step(step_ - 1, demo_scene::tick_interval);
        time_current_ = time;
        anchor_ = { .t_base = time_previous_, .wall_base = now, .rate = 1.0 };

        present(); // 4
        scene_.update_world_transforms(); // 5
        publish(); // 6
        tick_open_ = true; // 7 runs at the start of the next tick
        after_publish();
    }

    void simulation_loop::republish()
    {
        // Commands may have changed the scene (Reset destroys entities): the transforms are brought up to date first,
        // so the representation reads current worlds. Nodes that didn't change aren't touched, and previous_world
        // stays as the last tick left it.
        scene_.update_world_transforms();
        present(); // 4
        scene_.update_world_transforms(); // 5
        publish(); // 6
        after_publish();
    }

    void simulation_loop::present()
    {
        if (representation_ != nullptr)
        {
            representation_->update(scene_, presentation_, time_current_);
        }
        apply_visibility();
        apply_selection_flags();
    }

    void simulation_loop::publish()
    {
        scene::snapshot& target = snapshots_.begin_write();
        target.step = step_;
        target.time_previous = time_previous_;
        target.time_current = time_current_;
        target.anchor = anchor_;
        scene_.make_snapshot(target);
        snapshots_.publish();
        ++publishes_;
        dirty_ = false; // a tick's publish includes the pending presentation changes (03 §4.4)
    }

    void simulation_loop::after_publish()
    {
        std::vector<scene::tree_change> changes = scene_.take_tree_changes();
        if (!changes.empty())
        {
            sink_.tree_changed(std::move(changes));
        }

        // Staleness (08 §8.4): after the tree changes, so a new entity is in the tree before its marker
        if (representation_ != nullptr)
        {
            std::vector<representation::stale_change> stale = representation_->take_stale_changes();
            if (!stale.empty())
            {
                sink_.stale_changed(std::move(stale));
            }
        }

        // The selected entity's values may have changed with the tick
        if (presentation_.selected != 0)
        {
            selected_pending_ = true;
        }

        // The follow target: the selected vehicle, otherwise the primary one (12 §5). Posted when it changes and when
        // its extent does; its world bounds change with every turn, so they don't decide.
        std::optional<entity> target;
        if (const std::optional<entity> selected =
                presentation_.selected != 0 ? scene_.find(presentation_.selected) : std::nullopt;
            selected && scene_.registry().all_of<vehicle>(*selected))
        {
            target = selected;
        }
        else
        {
            for (const auto [candidate, state] : scene_.registry().view<vehicle>().each())
            {
                if (state.primary)
                {
                    target = candidate;
                    break;
                }
            }
        }
        const scene::object_id target_id = target ? scene_.registry().get<identity>(*target).id : 0;
        const std::optional<Eigen::Vector3f> extent = target ? extent_of(scene_, *target) : std::nullopt;

        // The instance whose drawn pose the follow camera reads: the target's own mesh, otherwise its shape's part
        std::optional<entity> pose;
        if (target)
        {
            if (scene_.registry().all_of<mesh>(*target))
            {
                pose = target;
            }
            else if (representation_ != nullptr)
            {
                pose = representation_->pose_part(*target);
            }
        }
        const scene::object_id pose_id = pose ? scene_.registry().get<identity>(*pose).id : 0;

        if (!follow_posted_ || follow_id_ != target_id || follow_extent_ != extent || follow_pose_instance_ != pose_id)
        {
            follow_posted_ = true;
            follow_id_ = target_id;
            follow_extent_ = extent;
            follow_pose_instance_ = pose_id;
            sink_.follow_target_changed(
                { .id = target_id,
                  .bounds = target ? scene_.world_bounds(*target) : std::nullopt,
                  .pose_instance = pose_id,
                  .target_from_instance =
                      pose ? scene_.relative_transform(*target, *pose) : Eigen::Affine3f::Identity() });
        }

        post_status();
    }

    void simulation_loop::post_status()
    {
        refresh_failure();
        if (simulation_status current = status(); status_posted_ != current)
        {
            // A pause is when the layers a model has only asked about are looked for (12.23)
            if (run_ && current.state == clock_state::paused &&
                (!status_posted_ || status_posted_->state != clock_state::paused))
            {
                ask_layers();
            }
            status_posted_ = current;
            sink_.status_changed(std::move(current));
        }
    }

    simulation_status simulation_loop::status() const
    {
        if (!run_)
        {
            return { .state = demo_ ? clock_state::running : clock_state::stopped,
                     .local = true,
                     .step = step_,
                     .time = time_current_,
                     .effective_speed = demo_ ? 1.0 : 0.0,
                     .failure = failure_ };
        }
        simulation_status current{ .state = gui_state(controller_.state()),
                                   .local = false,
                                   .step = controller_.committed_step().value_or(0),
                                   .step_count = controller_.step_count(),
                                   .time = controller_.committed_time(),
                                   .effective_speed = controller_.state() == avis::simulation::clock_state::running ?
                                                          controller_.effective_speed() :
                                                          0.0,
                                   .processes = processes_,
                                   .long_step = long_step_,
                                   .failure = failure_ };
        if (const auto& reason = controller_.pause_reason();
            reason && reason->cause == avis::simulation::pause_cause::marker)
        {
            current.paused_by = std::format("{} at step {}", reason->marker_kind, reason->step);
            if (!reason->message.empty())
            {
                current.paused_by += std::format(": {}", reason->message);
            }
        }
        return current;
    }

    void simulation_loop::post_gui_updates(const clock::time_point now)
    {
        if (selected_pending_ && now >= last_selected_post_ + selected_interval)
        {
            const std::optional<entity> selected =
                presentation_.selected != 0 ? scene_.find(presentation_.selected) : std::nullopt;
            sink_.selected_entity_changed(selected ? std::optional{ scene_.reflect(*selected) } : std::nullopt);
            last_selected_post_ = now;
            selected_pending_ = false;
        }

        if (now >= next_statistics_)
        {
            sink_.statistics_changed(
                scene_.statistics(),
                representation_ != nullptr ? representation_->statistics() :
                                             representation::representation_statistics{});
            next_statistics_ += statistics_interval;
            if (next_statistics_ <= now)
            {
                next_statistics_ = now + statistics_interval;
            }
        }
    }

    void simulation_loop::create_helpers()
    {
        const result<entity> helpers =
            scene_.create_entity({ .name = helpers_name, .category = scene::entity_category::helper });
        if (!helpers)
        {
            log::get(logger_name)->error("simulation: the helpers group could not be created: {}", helpers.error());
        }
    }

    void simulation_loop::reset()
    {
        destroy_streamed_entities(scene_);

        // A new run starts with no per-entity toggles
        presentation_.entity_visible.clear();
        presentation_.entity_trails.clear();
        visibility_dirty_ = true;
    }

    void simulation_loop::select(const scene::object_id id)
    {
        scene::object_id resolved = 0;
        if (id != 0)
        {
            if (const std::optional<entity> found = scene_.find(id))
            {
                const entity owner = scene_.selection_target(*found);
                resolved = scene_.registry().get<identity>(owner).id;
            }
            else
            {
                log::get(logger_name)->debug("simulation: entity {:#x} can't be selected: it doesn't exist", id);
            }
        }
        if (resolved != presentation_.selected)
        {
            presentation_.selected = resolved;
            selected_pending_ = true;
        }
    }

    void simulation_loop::apply_selection_flags()
    {
        entt::registry& registry = scene_.registry();
        for (const entity flagged : flagged_)
        {
            if (scene_.alive(flagged) && registry.all_of<render_options>(flagged))
            {
                registry.patch<render_options>(
                    flagged,
                    [](render_options& options)
                    { options.flags &= ~avis::flags<scene::instance_flags>{ scene::instance_flags::selected }; });
            }
        }
        flagged_.clear();

        if (presentation_.selected == 0)
        {
            return;
        }
        const std::optional<entity> selected = scene_.find(presentation_.selected);
        if (!selected)
        {
            // Destroyed by the Driver, a tick or Reset: the selection clears (12 §6)
            presentation_.selected = 0;
            selected_pending_ = true;
            return;
        }

        const auto flag = [&](const entity target)
        {
            if (!registry.all_of<mesh>(target))
            {
                return;
            }
            static_cast<void>(registry.get_or_emplace<render_options>(target));
            registry.patch<render_options>(
                target, [](render_options& options) { options.flags |= scene::instance_flags::selected; });
            flagged_.push_back(target);
        };
        flag(*selected);
        for (const auto [helper, owner] : registry.view<represents>().each())
        {
            if (owner.owner == *selected)
            {
                flag(helper);
            }
        }
    }

    void simulation_loop::apply_visibility()
    {
        if (!visibility_dirty_ && visibility_version_ == scene_.scene_version())
        {
            return;
        }
        visibility_dirty_ = false;
        visibility_version_ = scene_.scene_version();

        entt::registry& registry = scene_.registry();
        for (const auto [target, who] : registry.view<identity>().each())
        {
            // Helpers follow their owner
            const identity* decider = &who;
            entity decider_entity = target;
            if (const represents* owner = registry.try_get<represents>(target);
                owner != nullptr && scene_.alive(owner->owner))
            {
                decider = &registry.get<identity>(owner->owner);
                decider_entity = owner->owner;
            }
            bool visible = presentation_.visible(decider->id, decider->category);

            // A host's entity in a layer turned off (12 §11.2)
            if (visible && !presentation_.hidden_layers.empty() &&
                network::protocol::source_of(decider->id) == network::protocol::entity_source::host)
            {
                if (const streamed_entity* streamed = registry.try_get<streamed_entity>(decider_entity);
                    streamed != nullptr && !streamed->layer.empty())
                {
                    visible = presentation_.layer_visible(
                        source_name(network::protocol::host_index_of(decider->id) + std::size_t{ 1 }), streamed->layer);
                }
            }

            const visibility* current = registry.try_get<visibility>(target);
            if (current == nullptr ? visible : current->visible == visible)
            {
                continue; // written only on a change, so the representation sees real changes
            }
            static_cast<void>(registry.get_or_emplace<visibility>(target));
            registry.patch<visibility>(target, [visible](visibility& value) { value.visible = visible; });
        }
    }

    void simulation_loop::mark_dirty(const clock::time_point now) noexcept
    {
        if (!dirty_)
        {
            dirty_ = true;
            dirty_since_ = now;
        }
    }

    bool simulation_loop::check_thread(const char* const operation) const noexcept
    {
        if (std::this_thread::get_id() == owner_thread_)
        {
            return true;
        }
        try
        {
            return AVIS_CHECK(
                logger_name,
                false,
                std::format("simulation_loop::{}: called off the simulation thread, which owns the scene", operation));
        }
        catch (...)
        {
            return false;
        }
    }

    // ---- The run ----

    void simulation_loop::handle_simulation(const simulation_command& command, const clock::time_point now)
    {
        const auto refused_after_fault = [&](const char* what)
        {
            if (!faulted_between_steps_)
            {
                return false;
            }
            log::get(logger_name)->info("simulation: '{}' refused: the run faulted; reload or stop it", what);
            return true;
        };
        std::visit(
            [&]<typename Command>(const Command& value)
            {
                if constexpr (std::is_same_v<Command, start_simulation>)
                {
                    start(now, false);
                }
                else if constexpr (std::is_same_v<Command, reload_run>)
                {
                    start(now, true);
                }
                else if constexpr (std::is_same_v<Command, pause_simulation>)
                {
                    carry_out(controller_.pause(now), "pause", now);
                }
                else if constexpr (std::is_same_v<Command, resume_simulation>)
                {
                    if (!refused_after_fault("resume"))
                    {
                        carry_out(controller_.resume(now), "resume", now);
                    }
                }
                else if constexpr (std::is_same_v<Command, single_step>)
                {
                    if (!refused_after_fault("single step"))
                    {
                        carry_out(controller_.single_step(now), "single step", now);
                    }
                }
                else if constexpr (std::is_same_v<Command, retry_step>)
                {
                    if (!refused_after_fault("retry step"))
                    {
                        result<avis::simulation::tick_actions> retried = controller_.retry(now);
                        if (retried)
                        {
                            failure_.reset();
                        }
                        carry_out(std::move(retried), "retry step", now);
                    }
                }
                else if constexpr (std::is_same_v<Command, stop_simulation>)
                {
                    result<avis::simulation::tick_actions> stopped = controller_.stop(now);
                    if (stopped)
                    {
                        failure_.reset();
                        faulted_between_steps_ = false;
                    }
                    carry_out(std::move(stopped), "stop", now);
                }
                else if constexpr (std::is_same_v<Command, set_speed>)
                {
                    const result<avis::simulation::time_scale> scale =
                        value.maximum ? result<avis::simulation::time_scale>{ avis::simulation::time_scale::max() } :
                                        avis::simulation::time_scale::from_double(value.scale);
                    if (!scale)
                    {
                        log::get(logger_name)->info("simulation: speed {} refused: {}", value.scale, scale.error());
                        return;
                    }
                    carry_out(controller_.set_scale(*scale, now), now);
                }
                else if constexpr (std::is_same_v<Command, set_pause_on>)
                {
                    controller_.set_pause_set(value.pauses);
                }
            },
            command);
    }

    void simulation_loop::start(const clock::time_point now, const bool reload)
    {
        const auto refuse = [&](std::string message)
        {
            log::get(logger_name)->info("simulation: {} refused: {}", reload ? "reload" : "start", message);
            failure_ = run_failure{ .message = std::move(message) };
        };

        std::unique_ptr<lockstep_run> prepared;
        if (reload)
        {
            if (!run_)
            {
                refuse("there's no run to reload");
                return;
            }
            if (controller_.state() != avis::simulation::clock_state::stopped)
            {
                // Stop without the unload: the load that follows restarts the run at step 0 (02 §5.5)
                result<avis::simulation::tick_actions> stopped = controller_.stop(now);
                if (!stopped)
                {
                    refuse(stopped.error().message);
                    return;
                }
                stopped->send_unload = false;
                carry_out(*stopped, now);
            }
            prepared = std::move(run_);
        }
        else
        {
            if (controller_.state() != avis::simulation::clock_state::stopped)
            {
                log::get(logger_name)
                    ->info(
                        "simulation: start refused: the clock is {}", avis::simulation::to_string(controller_.state()));
                return;
            }
            if (runs_ == nullptr)
            {
                refuse("open a run and bind its World and hosts first");
                return;
            }
            result<std::unique_ptr<lockstep_run>> made = runs_->prepare(wake_);
            if (!made)
            {
                refuse(made.error().message);
                return;
            }
            prepared = std::move(*made);
        }

        result<avis::simulation::tick_actions> started = controller_.start({}, prepared->delta_time(), now);
        if (!started)
        {
            refuse(started.error().message);
            if (reload)
            {
                run_ = std::move(prepared);
            }
            return;
        }

        run_ = std::move(prepared);
        demo_.reset();
        failure_.reset();
        faulted_between_steps_ = false;
        markers_.clear();
        hosts_.clear();
        step_sent_.reset();
        sink_.history_started({ .delta_time = run_->delta_time(), .plots = run_->plots() });
        ++capture_generation_; // the last run's captures go
        check_in_flight_ = false;
        remove_capture_helpers();

        // The scenario's layers are on (a reload: the ones turned on since); none is hidden
        std::vector<host_layers> layers = run_->layers();
        layers_reported_.clear();
        for (const host_layers& host : layers)
        {
            layers_reported_[host.host].insert(host.layers.begin(), host.layers.end());
        }
        presentation_.hidden_layers.clear();
        visibility_dirty_ = true;
        if (sensor_observer* observer = run_->observer())
        {
            for (std::size_t host = 0; host < observer->host_count(); ++host)
            {
                observer->show_objects(scene_, host, false); // a reload keeps its observer
            }
        }
        sink_.layers_started(std::move(layers));
        processes_ = run_->statuses(now);
        long_step_.clear();
        controller_.set_pause_set(avis::simulation::pause_set::resolve(configured_pauses_, run_->pause_on()));
        virtual_clock_.reset();

        // The run starts from an empty scene at step 0; the tiles of the last run stay until the World's replace them
        if (tick_open_)
        {
            scene_.end_tick();
            tick_open_ = false;
        }
        reset();
        step_ = 0;
        time_previous_ = avis::simulation::simulation_duration{ 0 };
        time_current_ = avis::simulation::simulation_duration{ 0 };
        carry_out(*started, now);
    }

    void simulation_loop::carry_out(
        result<avis::simulation::tick_actions> actions, const char* const what, const clock::time_point now)
    {
        if (!actions)
        {
            log::get(logger_name)->info("simulation: '{}' refused: {}", what, actions.error().message);
            return;
        }
        carry_out(*actions, now);
    }

    void simulation_loop::carry_out(const avis::simulation::tick_actions& actions, const clock::time_point now)
    {
        if (actions.send_load && run_)
        {
            if (result<void> sent = run_->load(now); !sent)
            {
                failure_ = run_failure{ .failure = lockstep_failure::load_failed, .message = sent.error().message };
                carry_out(controller_.load_completed(false, 0, now), "load completed", now);
            }
        }
        if (actions.send_unload && run_)
        {
            run_->unload(now);
        }
        if (actions.publish_snapshot)
        {
            // A commit that also holds the clock (a pause on marker, end of data) publishes with the held anchor
            publish_step(actions.publish_snapshot->step, actions.republish.value_or(actions.publish_snapshot->anchor));
        }
        else if (actions.republish)
        {
            anchor_ = *actions.republish;
            republish();
        }
        if (actions.send_step && run_)
        {
            const avis::simulation::send_step_action& step = *actions.send_step;
            const network::protocol::world::step_request request{ .step_index = step.step,
                                                                  .simulation_time_ns = step.simulation_time.count(),
                                                                  .delta_time_ns = step.delta_time.count() };
            step_sent_ = now;
            if (result<void> sent = run_->step(request, now); !sent)
            {
                failure_ = run_failure{ .failure = lockstep_failure::request_failed,
                                        .message = sent.error().message,
                                        .step = step.step };
                carry_out(
                    controller_.step_failed(avis::simulation::step_failure_kind::failure, sent.error().message, now),
                    "step failed",
                    now);
            }
        }
        wake_at_ = actions.wake_at;
    }

    void simulation_loop::handle_event(lockstep_event& event, const clock::time_point now)
    {
        std::visit(
            [&]<typename Event>(Event& value)
            {
                if constexpr (std::is_same_v<Event, load_finished>)
                {
                    loaded(value, now);
                }
                else if constexpr (std::is_same_v<Event, step_completed>)
                {
                    completed(value, now);
                }
                else if constexpr (std::is_same_v<Event, step_failed>)
                {
                    failed(value, now);
                }
                else if constexpr (std::is_same_v<Event, layers_answered>)
                {
                    if (!value.ok)
                    {
                        log::get(logger_name)
                            ->warn("simulation: {} didn't take its layers: {}", value.host, value.message);
                    }
                    report_layers(value.host, value.known);
                }
                else
                {
                    for (const std::string& problem : value.problems)
                    {
                        log::get(logger_name)->warn("simulation: unload: {}", problem);
                    }
                }
            },
            event);
    }

    void simulation_loop::loaded(load_finished& finished, const clock::time_point now)
    {
        if (controller_.state() != avis::simulation::clock_state::loading)
        {
            log::get(logger_name)->debug("simulation: a load finished in {}", to_string(controller_.state()));
            return;
        }
        for (const load_problem& problem : finished.problems)
        {
            log::get(logger_name)
                ->info("load: {}: {} {}", problem.process, problem.diagnostic.path, problem.diagnostic.message);
        }
        sink_.load_problems_received(finished.problems);
        if (!finished.ok)
        {
            failure_ = run_failure{ .failure = finished.failure.value_or(lockstep_failure::load_failed),
                                    .message = load_message(finished) };
            carry_out(controller_.load_completed(false, 0, now), "load completed", now);
            return;
        }

        run_description description{ .mesh_files = run_->mesh_files() };
        if (finished.world)
        {
            for (std::size_t index = 0; index < finished.world->hosts.size(); ++index)
            {
                description.hosts.push_back(
                    { .id = finished.world->hosts[index].host_id,
                      .index = static_cast<std::uint8_t>(index),
                      .vehicle = finished.world->hosts[index].vehicle_entity });
            }
        }
        hosts_ = description.hosts;
        applier_.begin_run(scene_, std::move(description));
        {
            run_details details{ .world = finished.world, .hosts = finished.hosts };
            for (const host_layers& host : run_->layers())
            {
                details.host_ids.push_back(host.host);
            }
            details.hosts.resize(details.host_ids.size());
            sink_.run_details_received(std::move(details));
        }
        if (sensor_observer* observer = run_->observer())
        {
            observer->begin_run(scene_);
            for (std::size_t host = 0; host < finished.hosts.size() && host < observer->host_count(); ++host)
            {
                if (!finished.hosts[host])
                {
                    continue;
                }
                if (result<void> set = observer->set_sensors(host, finished.hosts[host]->sensors); !set)
                {
                    log::get(logger_name)
                        ->warn("simulation: the sensors of host {} can't be shown: {}", host, set.error());
                }
            }
        }
        carry_out(controller_.load_completed(true, finished.step_count, now), "load completed", now);
    }

    void simulation_loop::completed(step_completed& completed, const clock::time_point now)
    {
        const avis::simulation::step_index k = completed.result.step_index;
        const bool expected = controller_.state() != avis::simulation::clock_state::stopped &&
                              (controller_.in_flight_step() == k || controller_.failed_step() == k);
        if (!expected)
        {
            log::get(logger_name)->debug("simulation: step {} completed after the run went on; dropped", k);
            static_cast<void>(run_->take(completed.result));
            return;
        }
        const std::vector<avis::simulation::marker> markers = apply_result(completed.result, now);
        if (completed.result.status == network::protocol::world::step_status::end_of_data)
        {
            carry_out(controller_.end_of_data(k, now, markers), "end of data", now);
        }
        else
        {
            carry_out(controller_.step_committed(k, now, markers), "step committed", now);
        }
    }

    void simulation_loop::failed(const step_failed& failure, const clock::time_point now)
    {
        failure_ = run_failure{
            .failure = failure.failure, .process = failure.process, .message = failure.message, .step = failure.step
        };
        if (failure.failure == lockstep_failure::host_fault)
        {
            const avis::simulation::marker fault{ .kind = avis::simulation::marker_kind::host_fault,
                                                  .host_id = failure.process,
                                                  .message = failure.message,
                                                  .step =
                                                      failure.step.value_or(controller_.committed_step().value_or(0)) };
            markers_.push_back(fault);
            sink_.history_marker_added({ .marker = fault, .source = failure.process });
        }
        const avis::simulation::step_failure_kind kind = kind_of(failure.failure);
        if (failure.step && controller_.in_flight_step() == failure.step)
        {
            carry_out(controller_.step_failed(kind, describe(*failure_), now), "step failed", now);
            return;
        }
        if (controller_.state() == avis::simulation::clock_state::loading)
        {
            carry_out(controller_.load_completed(false, 0, now), "load completed", now);
            return;
        }
        // Between steps: a peer lost. The clock pauses; a fault leaves only Reload Run and Stop.
        if (kind == avis::simulation::step_failure_kind::fault)
        {
            faulted_between_steps_ = true;
        }
        if (controller_.state() == avis::simulation::clock_state::running)
        {
            carry_out(controller_.pause(now), "pause", now);
        }
    }

    std::string simulation_loop::source_name(const std::size_t source) const
    {
        if (source == 0)
        {
            return "world";
        }
        return source <= hosts_.size() ? hosts_[source - 1].id : std::format("host-{}", source - 1);
    }

    void simulation_loop::set_layers(const set_debug_layers& command)
    {
        std::unordered_set<std::string> hidden{ command.hidden.begin(), command.hidden.end() };
        if (hidden.empty())
        {
            presentation_.hidden_layers.erase(command.host);
        }
        else
        {
            presentation_.hidden_layers[command.host] = std::move(hidden);
        }
        visibility_dirty_ = true;

        if (run_)
        {
            if (result<void> sent = run_->set_layers(command.host, command.enabled); !sent)
            {
                log::get(logger_name)
                    ->warn("simulation: the layers of {} weren't sent: {}", command.host, sent.error());
            }
        }
    }

    void simulation_loop::show_objects(const set_objects_shown& command)
    {
        sensor_observer* const observer = run_ ? run_->observer() : nullptr;
        if (observer == nullptr)
        {
            return;
        }
        // The observer's hosts are in scenario order, like the run's layers
        const std::vector<host_layers> hosts = run_->layers();
        const auto found = std::ranges::find(hosts, command.host, &host_layers::host);
        const auto index = static_cast<std::size_t>(std::distance(hosts.begin(), found));
        if (found == hosts.end() || index >= observer->host_count())
        {
            log::get(logger_name)
                ->debug("simulation: '{}' isn't a host of the run: its objects aren't shown", command.host);
            return;
        }
        observer->show_objects(scene_, index, command.shown);
    }

    void simulation_loop::show_lidar(const set_lidar_shown& command)
    {
        sensor_observer* const observer = run_ ? run_->observer() : nullptr;
        if (observer == nullptr)
        {
            return;
        }
        const std::vector<host_layers> hosts = run_->layers();
        const auto found = std::ranges::find(hosts, command.host, &host_layers::host);
        const auto index = static_cast<std::size_t>(std::distance(hosts.begin(), found));
        if (found == hosts.end() || index >= observer->host_count())
        {
            log::get(logger_name)
                ->debug("simulation: '{}' isn't a host of the run: its lidar isn't shown", command.host);
            return;
        }
        // Held from the first step not sent yet: one in flight already went out without waiting for it
        const std::uint64_t first_held = controller_.in_flight_step() ?
                                             *controller_.in_flight_step() + 1 :
                                             (controller_.committed_step() ? *controller_.committed_step() + 1 : 0);
        if (!observer->show(scene_, index, command.sensor, command.shown, first_held))
        {
            log::get(logger_name)->debug("simulation: '{}' has no lidar named '{}'", command.host, command.sensor);
        }
    }

    void simulation_loop::capture(const capture_lidar& command)
    {
        if (!run_ || !controller_.committed_step())
        {
            log::get(logger_name)->warn("simulation: a capture needs a run with a committed step");
            return;
        }
        spawn_capture(lidar_capture_request(command.model, command.pose, command.parameters, false), false);
    }

    void simulation_loop::set_check(const set_sensor_check& command)
    {
        if (command.host.empty())
        {
            sensor_check_.reset();
            if (check_helper_ != entt::null && scene_.alive(check_helper_))
            {
                scene_.destroy_entity(check_helper_);
            }
            check_helper_ = entt::null;
            return;
        }
        sensor_check_ = command;
        request_check();
    }

    void simulation_loop::request_check()
    {
        if (!sensor_check_ || !run_ || check_in_flight_ || !controller_.committed_step())
        {
            return;
        }
        // From where the host's lidar is now, as the World committed it
        const std::optional<entity> sensor = find_sensor_entity(scene_, sensor_check_->host, sensor_check_->sensor);
        if (!sensor)
        {
            log::get(logger_name)
                ->debug(
                    "simulation: {}'s lidar '{}' isn't in the scene yet", sensor_check_->host, sensor_check_->sensor);
            return;
        }
        scene_.update_world_transforms(); // a helper made since the last step leaves them out of date
        const Eigen::Affine3f& world = scene_.world(*sensor);
        const network::protocol::pose pose{ .position = world.translation().cast<double>(),
                                            .orientation = Eigen::Quaternionf{ world.rotation() }.normalized() };
        check_in_flight_ = true;
        spawn_capture(lidar_capture_request(sensor_check_->model, pose, sensor_check_->parameters, true), true);
    }

    void simulation_loop::spawn_capture(network::protocol::world_host::capture_request request, const bool check)
    {
        const std::uint64_t generation = capture_generation_;
        const auto deliver = [inbox = captures_, wake = wake_, check, generation](result<capture_result> outcome)
        {
            {
                const std::scoped_lock lock{ inbox->mutex };
                inbox->finished.push_back({ .check = check, .generation = generation, .outcome = std::move(outcome) });
            }
            if (wake)
            {
                wake();
            }
        };
        capture_scope_.spawn(
            run_->capture(request) |
            stdexec::then([deliver](capture_result&& done) noexcept { deliver(std::move(done)); }) |
            stdexec::upon_error(
                [deliver]<typename Failure>(Failure failure) noexcept
                {
                    if constexpr (std::is_same_v<Failure, error>)
                    {
                        deliver(std::unexpected{ std::move(failure) });
                    }
                    else
                    {
                        deliver(std::unexpected{ make_error(std::exception_ptr{ std::move(failure) }) });
                    }
                }) |
            stdexec::upon_stopped(
                [deliver]() noexcept
                { deliver(std::unexpected{ make_error(generic_error_kind::cancelled, "stopped") }); }));
    }

    void simulation_loop::take_captures(const clock::time_point now)
    {
        std::vector<finished_capture> finished;
        {
            const std::scoped_lock lock{ captures_->mutex };
            finished.swap(captures_->finished);
        }
        for (finished_capture& done : finished)
        {
            if (done.generation != capture_generation_)
            {
                continue; // a run before this one
            }
            if (done.check)
            {
                check_in_flight_ = false;
                if (!sensor_check_)
                {
                    continue; // turned off meanwhile
                }
            }
            const char* const what = done.check ? "the sensor check" : "the capture";
            if (!done.outcome)
            {
                log::get(logger_name)->warn("simulation: {} failed: {}", what, done.outcome.error().message);
                continue;
            }
            const capture_result& capture = *done.outcome;
            if (capture.reply.status != network::protocol::world_host::request_status::ok)
            {
                std::string reasons;
                for (const network::protocol::diagnostic& diagnostic : capture.reply.diagnostics)
                {
                    reasons += reasons.empty() ? "" : "; ";
                    reasons += diagnostic.message;
                }
                log::get(logger_name)->warn("simulation: the World refused {}: {}", what, reasons);
                continue;
            }
            if (done.check && !capture.recorded)
            {
                log::get(logger_name)
                    ->info(
                        "simulation: the World has no recorded frame of the checked lidar at step {}",
                        capture.reply.header.step_index);
            }
            auto geometry = capture_geometry(capture);
            if (!geometry)
            {
                log::get(logger_name)->warn("simulation: {} can't be drawn: {}", what, geometry.error().message);
                continue;
            }

            // A helper of the Workbench's at the root, replaced by the next one
            entity& helper = done.check ? check_helper_ : capture_helper_;
            if (helper != entt::null && !scene_.alive(helper))
            {
                helper = entt::null;
            }
            if (helper == entt::null)
            {
                auto created = scene_.create_entity(
                    { .name = std::string{ done.check ? sensor_check_helper_name : capture_helper_name },
                      .category = scene::entity_category::helper });
                if (!created)
                {
                    log::get(logger_name)->warn("simulation: {} can't be drawn: {}", what, created.error().message);
                    continue;
                }
                helper = *created;
            }
            scene_.registry().emplace_or_replace<belief_geometry>(helper, std::move(*geometry));
            mark_dirty(now);
        }
    }

    void simulation_loop::remove_capture_helpers()
    {
        for (entity* helper : { &capture_helper_, &check_helper_ })
        {
            if (*helper != entt::null && scene_.alive(*helper))
            {
                scene_.destroy_entity(*helper);
            }
            *helper = entt::null;
        }
    }

    void simulation_loop::apply_sun()
    {
        if (run_sun_)
        {
            // The override's sun as the World computes it (04a §8): azimuth clockwise from north (+y), towards +x
            Eigen::Vector3f towards = run_sun_->direction;
            const std::optional<network::protocol::world::sun_override> override =
                run_ ? run_->sun_override() : std::nullopt;
            if (override)
            {
                const float horizontal = std::cos(override->elevation);
                towards = { horizontal * std::sin(override->azimuth),
                            horizontal * std::cos(override->azimuth),
                            std::sin(override->elevation) };
                if (override->illuminance > 0.0f)
                {
                    presentation_.environment.sun_illuminance = override->illuminance;
                }
            }
            if (towards.squaredNorm() > 0.0f)
            {
                presentation_.environment.sun_direction = -towards.normalized(); // the light travels away from it
            }
        }
        scene_.set_environment(presentation_.environment);
    }

    void simulation_loop::ask_layers()
    {
        for (host_layers& host : run_->layers())
        {
            if (result<void> sent = run_->set_layers(host.host, std::move(host.layers)); !sent)
            {
                log::get(logger_name)->debug("simulation: {} wasn't asked its layers: {}", host.host, sent.error());
            }
        }
    }

    void simulation_loop::report_layers(const std::string& host, const std::vector<std::string>& layers)
    {
        std::unordered_set<std::string>& reported = layers_reported_[host];
        host_layers fresh{ .host = host };
        for (const std::string& layer : layers)
        {
            if (!layer.empty() && reported.insert(layer).second)
            {
                fresh.layers.push_back(layer);
            }
        }
        if (!fresh.layers.empty())
        {
            sink_.layers_known(std::move(fresh));
        }
    }

    std::string simulation_loop::signal_of(const committed_signal& signal) const
    {
        // A host's own vehicle reads "host-a/control.steering"; another entity by its name, or its id without one
        const bool own_vehicle =
            signal.source > 0 && signal.source <= hosts_.size() && hosts_[signal.source - 1].vehicle == signal.entity;
        std::string entity_name;
        if (!own_vehicle)
        {
            const std::optional<entity> found = applier_.index().find(scene_, signal.entity);
            const identity* const named = found ? scene_.registry().try_get<identity>(*found) : nullptr;
            entity_name = named != nullptr && !named->name.empty() ? named->name : std::to_string(signal.entity);
        }
        return signal_name(source_name(signal.source), entity_name, signal.key);
    }

    std::vector<avis::simulation::marker>
        simulation_loop::apply_result(const network::protocol::world::step_result& result, const clock::time_point now)
    {
        const avis::simulation::step_index k = result.step_index;
        const avis::simulation::simulation_duration time = avis::simulation::time_of_step(k, controller_.delta_time());

        // Step 7 of the last tick (08 §9.6), deferred to here like the demo scene's
        if (tick_open_)
        {
            scene_.end_tick();
            tick_open_ = false;
        }

        // 1: the scene stream, source by source
        avis::result<std::vector<stream_message>> messages = run_->take(result);
        if (!messages)
        {
            log::get(logger_name)->warn("simulation: step {}: {}", k, messages.error());
            messages = std::vector<stream_message>{};
        }
        applied_step applied = applier_.apply(scene_, std::move(*messages), k, time);
        for (const error& problem : applied.problems)
        {
            log::get(logger_name)->warn("simulation: step {}: {}", k, problem.message);
        }
        if (applied.sun)
        {
            run_sun_ = applied.sun;
            apply_sun();
        }
        for (const committed_layer& layer : applied.layers)
        {
            if (layer.source > 0) // debug layers are the hosts'
            {
                report_layers(source_name(layer.source), { layer.layer });
            }
        }
        if (k == 0)
        {
            ask_layers();
        }

        // 2: the shown lidar samples, and the object boxes the World's records give
        if (sensor_observer* observer = run_->observer())
        {
            for (const error& problem : observer->apply(scene_, result))
            {
                log::get(logger_name)->warn("simulation: {}", problem.message);
            }
            observer->apply_objects(scene_, applied.objects);
        }

        // 3: the run history's signals and markers: the step's numeric properties, the timings, the timeline events
        // and a long step
        history_step history{ .step = k };
        history.samples.reserve(applied.signals.size());
        for (const committed_signal& signal : applied.signals)
        {
            history.samples.push_back(
                { .signal = signal_of(signal),
                  .value = signal.value,
                  .unit = signal.unit,
                  .entity = signal.entity,
                  .key = signal.key });
        }
        for (const network::protocol::world::process_timings& process : result.timings)
        {
            for (const network::protocol::phase_timing& phase : process.phases)
            {
                history.samples.push_back(
                    { .signal = timing_signal_name(process.process, phase.name),
                      .value = static_cast<double>(phase.microseconds) / 1000.0,
                      .unit = "ms" });
            }
        }

        for (const network::protocol::world::source_range& range : result.sources)
        {
            history.samples.push_back(
                { .signal = std::format("stream.{}.messages", range.source.empty() ? "world" : range.source),
                  .value = static_cast<double>(range.stream_end - range.stream_first) });
        }

        std::vector<avis::simulation::marker> markers;
        markers.reserve(applied.events.size() + 1);
        for (const committed_event& event : applied.events)
        {
            markers.push_back(marker_of(event.event, k));
            history.markers.push_back(
                { .marker = markers.back(), .source = source_name(event.source), .entity = event.event.entity });
        }
        if (step_sent_ && controller_.in_flight_step() == k)
        {
            const clock::duration took = now - *step_sent_;
            if (took > run_->long_step_notice())
            {
                markers.push_back(
                    { .kind = avis::simulation::marker_kind::long_step,
                      .message = std::format(
                          "step {} took {:.1f} s",
                          k,
                          std::chrono::duration_cast<std::chrono::duration<double>>(took).count()),
                      .step = k });
                history.markers.push_back({ .marker = markers.back(), .source = "workbench" });
            }
        }
        markers_.insert(markers_.end(), markers.begin(), markers.end());
        sink_.history_appended(std::move(history));

        scene_.update_world_transforms();
        scene_.update_trails(time);
        return markers;
    }

    void
        simulation_loop::publish_step(const avis::simulation::step_index k, const avis::simulation::time_anchor& anchor)
    {
        const avis::simulation::simulation_duration delta_time = controller_.delta_time();
        step_ = k;
        time_current_ = avis::simulation::time_of_step(k, delta_time);
        time_previous_ = k > 0 ? avis::simulation::time_of_step(k - 1, delta_time) : time_current_;
        anchor_ = anchor;
        virtual_clock_.set_committed(time_current_);

        present(); // 4
        scene_.update_world_transforms(); // 5
        publish(); // 6
        tick_open_ = true; // 7 runs before the next step is applied
        after_publish();
        request_check(); // against the state just committed
    }

    void simulation_loop::refresh_failure()
    {
        if (!failure_)
        {
            return;
        }
        const avis::simulation::clock_state state = controller_.state();
        const auto& reason = controller_.pause_reason();
        failure_->can_retry = state == avis::simulation::clock_state::paused && reason &&
                              reason->cause == avis::simulation::pause_cause::failure && !controller_.faulted() &&
                              !faulted_between_steps_;
        failure_->can_reload = run_ != nullptr;
        failure_->can_stop = state != avis::simulation::clock_state::stopped;
    }

    // ---- simulation_thread ----

    result<std::unique_ptr<simulation_thread>> simulation_thread::start(
        threading::thread_pool& pool,
        scene::asset_cache& assets,
        scene::snapshot_buffer& snapshots,
        gui_sink& sink,
        simulation_settings settings)
    {
        std::unique_ptr<simulation_thread> made{ new simulation_thread{} };
        simulation_thread* const self = made.get();

        threading::thread_options options;
        options.on_exit = [](const std::optional<error>& failure)
        {
            if (failure)
            {
                log::get(logger_name)->critical("the simulation thread stopped with an error: {}", *failure);
            }
        };

        result<threading::thread_handle> started = pool.start(
            "simulation",
            [self, &assets, &snapshots, &sink, settings = std::move(settings)](const std::stop_token& stop)
            {
                // The world tiles' cache, before the representation that loads from it (12 §12)
                std::unique_ptr<world_tiles::tile_cache> tiles;
                if (settings.tile_cache && assets.io() != nullptr)
                {
                    if (result<std::unique_ptr<world_tiles::tile_cache>> opened =
                            world_tiles::tile_cache::open(*assets.io(), *settings.tile_cache))
                    {
                        tiles = std::move(*opened);
                        const std::u8string path = settings.tile_cache->path.u8string();
                        log::get(logger_name)
                            ->info(
                                "the tile cache at '{}' holds {} tile(s), {} MiB",
                                std::string{ path.begin(), path.end() },
                                tiles->count(),
                                tiles->size_bytes() >> 20);
                    }
                    else
                    {
                        log::get(logger_name)
                            ->error(
                                "the tile cache can't be opened, so world tiles are drawn as boxes: {}",
                                opened.error());
                    }
                }

                // Before the loop, which detaches it when it goes. Without one, nothing semantic is drawn.
                std::unique_ptr<representation::representation_system> representation;
                if (result<std::unique_ptr<representation::representation_system>> created =
                        representation::representation_system::create(
                            assets, { .font = settings.label_font, .tile_cache = tiles.get() }))
                {
                    representation = std::move(*created);
                }
                else
                {
                    log::get(logger_name)->error("the scene representation could not be created: {}", created.error());
                }
                simulation_loop loop{ assets,
                                      snapshots,
                                      sink,
                                      settings,
                                      simulation_loop::clock::now(),
                                      representation.get(),
                                      [self] { self->commands_.wake(); } };
                std::vector<simulation_command> commands;
                for (;;)
                {
                    loop.update(simulation_loop::clock::now());
                    if (!self->commands_.wait_and_drain(commands, loop.next_due(), stop))
                    {
                        break;
                    }
                    const simulation_loop::clock::time_point now = simulation_loop::clock::now();
                    for (const simulation_command& command : commands)
                    {
                        loop.handle(command, now);
                    }
                }
            },
            std::move(options));
        if (!started)
        {
            return std::unexpected(std::move(started.error()));
        }
        made->thread_ = std::move(*started);
        return made;
    }

    simulation_thread::~simulation_thread()
    {
        if (thread_)
        {
            thread_.request_stop();
            thread_.join();
        }
    }

    void simulation_thread::post(simulation_command command)
    {
        commands_.push(std::move(command));
    }
} // namespace avis::workbench::simulation
