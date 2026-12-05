#include "ui/camera_controller.h"

#include "rendering/frame_loop.h"
#include "ui/renderer_bridge.h"
#include "ui/selection_model.h"
#include "ui/simulation_bridge.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace avis::workbench::ui
{
    namespace
    {
        // The rig's subject for the simulation thread's follow target
        std::optional<rendering::follow_subject> subject_of(const simulation::follow_target& target)
        {
            if (target.id == 0)
            {
                return std::nullopt;
            }
            rendering::follow_subject subject{ .target = target.id,
                                               .pose_instance = target.pose_instance,
                                               .target_from_instance = target.target_from_instance };
            if (target.bounds && !target.bounds->empty())
            {
                subject.radius = 0.5f * (target.bounds->maximum - target.bounds->minimum).norm();
            }
            return subject;
        }

        Eigen::Vector2f delta(const QPointF& from, const QPointF& to)
        {
            return { static_cast<float>(to.x() - from.x()), static_cast<float>(to.y() - from.y()) };
        }

        bool is_motion_key(const int key) noexcept
        {
            switch (key)
            {
            case Qt::Key_W:
            case Qt::Key_A:
            case Qt::Key_S:
            case Qt::Key_D:
            case Qt::Key_Q:
            case Qt::Key_E:
                return true;
            default:
                return false;
            }
        }
    } // namespace

    camera_controller::camera_controller(
        simulation_bridge& simulation, renderer_bridge& renderer, selection_model& selection, QObject* parent) :
        QObject(parent),
        simulation_{ simulation },
        renderer_{ renderer },
        selection_{ selection }
    {
        QObject::connect(
            &simulation_, &simulation_bridge::follow_target_updated, this, &camera_controller::on_follow_target);
        QObject::connect(&renderer_, &renderer_bridge::picks_available, this, &camera_controller::on_picks);
        QObject::connect(
            &simulation_, &simulation_bridge::selected_entity_updated, this, &camera_controller::on_selected_entity);
    }

    void camera_controller::set_frame_loop(rendering::frame_loop* const frames)
    {
        frames_ = frames;
        const rendering::camera_mode mode = mode_;
        change_rig(
            [&](rendering::camera_rig& rig)
            {
                rig.set_follow_settings(settings_);
                rig.set_subject(subject_of(simulation_.follow_target()));
                rig.set_mode(mode);
            });
    }

    void camera_controller::set_follow_settings(const rendering::follow_settings& settings)
    {
        settings_ = settings;
        change_rig([&](rendering::camera_rig& rig) { rig.set_follow_settings(settings_); });
    }

    void camera_controller::set_following(const bool follow)
    {
        const rendering::camera_mode mode = follow ? rendering::camera_mode::follow : rendering::camera_mode::free_fly;
        if (frames_ == nullptr)
        {
            if (mode != mode_)
            {
                mode_ = mode;
                Q_EMIT mode_changed();
            }
            return;
        }
        change_rig([mode](rendering::camera_rig& rig) { rig.set_mode(mode); });
    }

    void camera_controller::frame_selection()
    {
        // The values the simulation thread posted last, while they're the selection's
        const std::optional<scene::reflected_entity>& selected = simulation_.selected_entity();
        if (!selected || selected->id != selection_.selected_id())
        {
            pending_frame_ = selection_.selected_id(); // 0: nothing to wait for
            return;
        }
        pending_frame_ = 0;
        const std::optional<rendering::bounding_sphere> sphere =
            rendering::framing_sphere(selected->world_bounds, selected->world_position);
        if (sphere)
        {
            change_rig([&](rendering::camera_rig& rig) { rig.frame(*sphere); });
        }
    }

    void camera_controller::mouse_pressed(const QMouseEvent& event)
    {
        if (buttons_ == Qt::NoButton)
        {
            press_position_ = event.position();
            dragged_ = false;
        }
        last_position_ = event.position();
        buttons_ = event.buttons();
        update_motion();
    }

    void camera_controller::mouse_moved(const QMouseEvent& event)
    {
        const QPointF position = event.position();
        const QPointF travelled = position - press_position_;
        if (!dragged_ && std::hypot(travelled.x(), travelled.y()) >= click_distance)
        {
            dragged_ = true;
        }
        const Eigen::Vector2f pixels = delta(last_position_, position);
        last_position_ = position;
        if (!dragged_)
        {
            return;
        }
        if (buttons_.testFlag(Qt::RightButton))
        {
            change_rig(
                [&](rendering::camera_rig& rig)
                {
                    rig.set_mode(rendering::camera_mode::free_fly);
                    rig.look(pixels);
                });
        }
        else if (buttons_.testFlag(Qt::LeftButton))
        {
            change_rig([&](rendering::camera_rig& rig) { rig.orbit(pixels); });
        }
    }

    void camera_controller::click_ray(
        const rendering::camera& camera,
        const QPointF& position,
        const QSizeF& size,
        Eigen::Vector3f& origin,
        Eigen::Vector3f& direction)
    {
        // View space looks down -Z with +Y up and +X right
        const float width = std::max(1.0f, static_cast<float>(size.width()));
        const float height = std::max(1.0f, static_cast<float>(size.height()));
        const float x = 2.0f * static_cast<float>(position.x()) / width - 1.0f;
        const float y = 1.0f - 2.0f * static_cast<float>(position.y()) / height;
        const float tangent = std::tan(camera.vertical_field_of_view * 0.5f);
        const Eigen::Vector3f view_direction{ x * tangent * width / height, y * tangent, -1.0f };
        origin = camera.world_from_view.translation();
        direction = (camera.world_from_view.linear() * view_direction).normalized();
    }

    void camera_controller::mouse_released(const QMouseEvent& event, const qreal device_pixel_ratio, const QSizeF& size)
    {
        const bool click = event.button() == Qt::LeftButton && buttons_ == Qt::LeftButton && !dragged_;
        const bool menu = event.button() == Qt::RightButton && buttons_ == Qt::RightButton && !dragged_;
        buttons_ = event.buttons();
        update_motion();
        if (menu)
        {
            Q_EMIT context_menu_requested(event.position().x(), event.position().y());
            return;
        }
        if (!click || frames_ == nullptr)
        {
            return;
        }
        if (ground_pick_ && !size.isEmpty())
        {
            rendering::camera camera;
            frames_->update_camera([&](rendering::camera_rig& rig) { camera = rig.camera(); });
            Eigen::Vector3f origin;
            Eigen::Vector3f direction;
            click_ray(camera, event.position(), size, origin, direction);
            if (ground_pick_(origin, direction))
            {
                return;
            }
        }
        const QPointF pixel = event.position() * device_pixel_ratio;
        if (pixel.x() < 0.0 || pixel.y() < 0.0)
        {
            return;
        }
        frames_->request_pick(
            { .x = static_cast<std::uint32_t>(pixel.x()), .y = static_cast<std::uint32_t>(pixel.y()) });
    }

    std::optional<rendering::camera> camera_controller::current_camera() const
    {
        if (frames_ == nullptr)
        {
            return std::nullopt;
        }
        return frames_->camera_state().camera();
    }

    void camera_controller::wheel_turned(const QWheelEvent& event)
    {
        // 120 units per notch
        const float steps = static_cast<float>(event.angleDelta().y()) / 120.0f;
        if (steps != 0.0f)
        {
            change_rig([steps](rendering::camera_rig& rig) { rig.adjust_speed(steps); });
        }
    }

    bool camera_controller::key_pressed(const QKeyEvent& event)
    {
        fast_ = event.modifiers().testFlag(Qt::ShiftModifier);
        if (event.key() == Qt::Key_F && !event.isAutoRepeat())
        {
            frame_selection();
            return true;
        }
        if (is_motion_key(event.key()))
        {
            held_keys_.insert(event.key());
            update_motion();
            return true;
        }
        if (event.key() == Qt::Key_Shift)
        {
            update_motion();
            return true;
        }
        return false;
    }

    bool camera_controller::key_released(const QKeyEvent& event)
    {
        if (event.isAutoRepeat())
        {
            return is_motion_key(event.key());
        }
        fast_ = event.modifiers().testFlag(Qt::ShiftModifier);
        const bool used = held_keys_.remove(event.key()) || event.key() == Qt::Key_Shift;
        update_motion();
        return used;
    }

    void camera_controller::input_lost()
    {
        held_keys_.clear();
        buttons_ = Qt::NoButton;
        fast_ = false;
        update_motion();
    }

    void camera_controller::change_rig(const std::function<void(rendering::camera_rig&)>& change)
    {
        if (frames_ == nullptr)
        {
            return;
        }
        rendering::camera_mode mode = mode_;
        frames_->update_camera(
            [&](rendering::camera_rig& rig)
            {
                change(rig);
                mode = rig.mode();
            });
        if (mode != mode_)
        {
            mode_ = mode;
            Q_EMIT mode_changed();
        }
    }

    void camera_controller::on_follow_target()
    {
        const std::optional<rendering::follow_subject> subject = subject_of(simulation_.follow_target());
        change_rig([&](rendering::camera_rig& rig) { rig.set_subject(subject); });
    }

    void camera_controller::on_picks()
    {
        const std::vector<rendering::pick_result> picks = renderer_.take_picks();
        if (picks.empty())
        {
            return;
        }
        // The newest click decides
        const rendering::pick_result& pick = picks.back();
        if (pick.hit)
        {
            selection_.select(pick.hit->object_id);
        }
        else
        {
            selection_.clear();
        }
    }

    void camera_controller::on_selected_entity()
    {
        const std::optional<scene::reflected_entity>& selected = simulation_.selected_entity();
        if (pending_frame_ == 0 || !selected)
        {
            return;
        }
        if (pending_frame_ == selection_.selected_id() && selected->id == pending_frame_)
        {
            frame_selection();
        }
        else if (pending_frame_ != selection_.selected_id())
        {
            pending_frame_ = 0; // selected something else meanwhile
        }
    }

    void camera_controller::update_motion()
    {
        // WASD/QE move only while RMB is held (12 §5)
        Eigen::Vector3f axes = Eigen::Vector3f::Zero();
        if (buttons_.testFlag(Qt::RightButton))
        {
            const auto held = [&](const int key) { return held_keys_.contains(key) ? 1.0f : 0.0f; };
            axes = { held(Qt::Key_D) - held(Qt::Key_A),
                     held(Qt::Key_E) - held(Qt::Key_Q),
                     held(Qt::Key_W) - held(Qt::Key_S) };
        }
        const bool fast = fast_;
        change_rig(
            [&](rendering::camera_rig& rig)
            {
                if (!axes.isZero())
                {
                    rig.set_mode(rendering::camera_mode::free_fly);
                }
                rig.set_motion(axes, fast);
            });
    }
} // namespace avis::workbench::ui
