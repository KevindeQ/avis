#ifndef AVIS_WORKBENCH_UI_CAMERA_CONTROLLER_H
#define AVIS_WORKBENCH_UI_CAMERA_CONTROLLER_H

// The viewport's input (docs/design/12-workbench.md §5): Qt's mouse and key events, forwarded by the Viewport item,
// become changes of the frame loop's camera rig (rendering/camera_rig.h, where the maths are) and picking requests.
//
// - Free fly: RMB held with WASD/QE moves, the mouse looks, Shift is 4× faster, the wheel scales the speed. An RMB
//   drag while following switches to free fly at the current viewpoint, so the camera can always be grabbed.
// - Follow: an LMB drag orbits. The target is the simulation thread's follow target (the selected vehicle, otherwise
//   the primary one); losing it switches to free fly.
// - F frames the selection (frame_selection, also for the scene tree's double-click).
// - An LMB click without a drag picks: the renderer reads the object id under the cursor, and the selection model
//   selects it (its owner, for a helper, as scene::selection_target does). Nothing under the cursor clears the
//   selection.
// - While a ground pick is set (the run editor's spawn picking, 12.25), a click first casts a ray through the cursor
//   from the rig's camera and offers it to the pick; when the pick takes it, nothing is selected.
//
// GUI thread only.

#include "rendering/camera_rig.h"

#include <QObject>
#include <QPointF>
#include <QSet>
#include <QSizeF>

#include <functional>
#include <optional>

class QKeyEvent;
class QMouseEvent;
class QWheelEvent;

namespace avis::workbench::rendering
{
    class frame_loop;
}

namespace avis::workbench::ui
{
    class renderer_bridge;
    class selection_model;
    class simulation_bridge;

    class camera_controller final : public QObject
    {
        Q_OBJECT
        // Follow (true) or free fly (false); the View menu's camera mode
        Q_PROPERTY(bool following READ following WRITE set_following NOTIFY mode_changed)

    public:
        // The bridges and the selection must outlive the controller; picks select through `selection`
        camera_controller(
            simulation_bridge& simulation,
            renderer_bridge& renderer,
            selection_model& selection,
            QObject* parent = nullptr);

        // The frame loop whose rig the controller drives, once graphics have started; null: none (input is dropped).
        // Hands it the follow settings, the mode and the current follow target.
        void set_frame_loop(rendering::frame_loop* frames);

        void set_follow_settings(const rendering::follow_settings& settings);

        // A click's ray in the run frame (origin, unit direction); true when it was used. Empty: none.
        using ground_pick = std::function<bool(const Eigen::Vector3f& origin, const Eigen::Vector3f& direction)>;
        void set_ground_pick(ground_pick pick)
        {
            ground_pick_ = std::move(pick);
        }

        // The ray through a point of a view of `size` (logical pixels, from the top-left) from `camera`
        static void click_ray(
            const rendering::camera& camera,
            const QPointF& position,
            const QSizeF& size,
            Eigen::Vector3f& origin,
            Eigen::Vector3f& direction);

        bool following() const noexcept
        {
            return mode_ == rendering::camera_mode::follow;
        }

        void set_following(bool follow);

        // Frames the selected entity (12 §5): its world bounds, or a 2 m sphere around it when it draws nothing.
        // Does nothing without a selection. Before the simulation thread posted the selected entity's values (a
        // selection made just now, from the scene tree), it frames them when they arrive, unless the selection changed.
        Q_INVOKABLE void frame_selection();

        // ---- from the Viewport item: positions in logical pixels from its top-left corner ----
        void mouse_pressed(const QMouseEvent& event);
        void mouse_moved(const QMouseEvent& event);
        // `device_pixel_ratio` maps a click to the picking target's pixels; `size` is the item's (the ground pick's
        // ray)
        void mouse_released(const QMouseEvent& event, qreal device_pixel_ratio, const QSizeF& size = {});
        void wheel_turned(const QWheelEvent& event);
        // True when the key was used
        bool key_pressed(const QKeyEvent& event);
        bool key_released(const QKeyEvent& event);
        // The item lost focus or the window was deactivated: nothing stays held
        void input_lost();

        // A press that moves less than this (logical pixels) is a click
        static constexpr qreal click_distance = 4.0;

        // The rig's camera now; none before graphics started
        std::optional<rendering::camera> current_camera() const;

    Q_SIGNALS:
        void mode_changed();
        // A right click that didn't drag: the viewport's context menu at that point (logical pixels, 12.28)
        void context_menu_requested(qreal x, qreal y);

    private:
        // Runs `change` on the rig, then reads the mode back
        void change_rig(const std::function<void(rendering::camera_rig&)>& change);
        void on_follow_target();
        void on_picks();
        void on_selected_entity();
        void update_motion();

        simulation_bridge& simulation_;
        renderer_bridge& renderer_;
        selection_model& selection_;
        rendering::frame_loop* frames_ = nullptr;
        rendering::follow_settings settings_;
        ground_pick ground_pick_;
        scene::object_id pending_frame_ = 0; // frame_selection() waits for its values

        rendering::camera_mode mode_ = rendering::camera_mode::follow; // the default (04 §2.2: visualization.camera)

        // Mouse state
        Qt::MouseButtons buttons_;
        QPointF press_position_;
        QPointF last_position_;
        bool dragged_ = false; // the press moved past click_distance
        QSet<int> held_keys_;
        bool fast_ = false;
    };
} // namespace avis::workbench::ui

#endif
