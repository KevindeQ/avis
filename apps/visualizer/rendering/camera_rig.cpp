#include "rendering/camera_rig.h"

#include "rendering/extraction.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>

namespace avis::visualizer::rendering
{
    namespace
    {
        constexpr float degrees = std::numbers::pi_v<float> / 180.0f;
        constexpr float maximum_pitch = 89.0f * degrees; // free fly: never straight up or down, where yaw is lost
        constexpr float minimum_elevation = -5.0f * degrees; // follow: the orbit stays above the ground…
        constexpr float maximum_elevation = 85.0f * degrees; // …and short of overhead
        constexpr float default_look_distance = 10.0f; // following before a target was seen

        // The camera at `eye` looking at `target`, keeping `like`'s field of view and planes
        camera aimed(const Eigen::Vector3f& eye, const Eigen::Vector3f& target, const camera& like)
        {
            camera made = look_at(eye, target, Eigen::Vector3f::UnitZ());
            made.vertical_field_of_view = like.vertical_field_of_view;
            made.near_plane = like.near_plane;
            made.far_plane = like.far_plane;
            return made;
        }

        // The offset's elevation (radians above the target's horizontal plane)
        float elevation_of(const Eigen::Vector3f& offset) noexcept
        {
            const float length = offset.norm();
            return length > 0.0f ? std::asin(std::clamp(offset.z() / length, -1.0f, 1.0f)) : 0.0f;
        }

        float ease_out(const float u) noexcept
        {
            const float rest = 1.0f - u;
            return 1.0f - rest * rest * rest;
        }
    } // namespace

    float follow_scale(const float radius) noexcept
    {
        return std::clamp(radius / follow_reference_radius, follow_minimum_scale, follow_maximum_scale);
    }

    void spring::step(const Eigen::Vector3f& target, const float lag_seconds, const float dt) noexcept
    {
        if (lag_seconds <= 0.0f)
        {
            position = target;
            velocity.setZero();
            return;
        }
        if (dt <= 0.0f)
        {
            return;
        }
        // x(t) = target + (e + (v + ω e) t) e^{−ωt}, the critically damped solution for the offset e = x − target
        const float omega = 2.0f / lag_seconds;
        const Eigen::Vector3f offset = position - target;
        const Eigen::Vector3f drift = (velocity + omega * offset) * dt;
        const float decay = std::exp(-omega * dt);
        position = target + (offset + drift) * decay;
        velocity = (velocity - omega * drift) * decay;
    }

    std::optional<Eigen::Affine3f> drawn_target_world(
        const scene::snapshot& snapshot,
        const follow_subject& subject,
        const std::chrono::steady_clock::time_point wall_now)
    {
        // Instances are sorted by id, then submesh
        const auto found = std::ranges::lower_bound(
            snapshot.instances, subject.pose_instance, std::less{}, &scene::render_instance::object_id);
        if (subject.pose_instance == 0 || found == snapshot.instances.end() ||
            found->object_id != subject.pose_instance)
        {
            return std::nullopt;
        }
        const float alpha = interpolate(snapshot, wall_now).alpha;
        const Eigen::Affine3f instance_world{ interpolate_world(found->world_previous, found->world_current, alpha) };
        return instance_world * subject.target_from_instance.inverse(Eigen::Affine);
    }

    std::optional<bounding_sphere>
        framing_sphere(const std::optional<scene::aabb>& bounds, const std::optional<Eigen::Vector3f>& position)
    {
        if (bounds && !bounds->empty())
        {
            const Eigen::Vector3f centre = 0.5f * (bounds->minimum + bounds->maximum);
            const float radius = 0.5f * (bounds->maximum - bounds->minimum).norm();
            return bounding_sphere{ .centre = centre, .radius = std::max(radius, 0.01f) };
        }
        if (position)
        {
            return bounding_sphere{ .centre = *position, .radius = unbounded_frame_radius };
        }
        return std::nullopt;
    }

    float framing_distance(const float radius, const float vertical_field_of_view, const float aspect_ratio) noexcept
    {
        const float horizontal =
            2.0f * std::atan(std::tan(0.5f * vertical_field_of_view) * std::max(aspect_ratio, 1e-3f));
        const float narrowest = std::min(vertical_field_of_view, horizontal);
        return radius * frame_margin / std::sin(0.5f * narrowest);
    }

    camera_rig::camera_rig(const rendering::camera& initial, follow_settings settings) :
        camera_{ initial },
        settings_{ settings }
    {
        enter_free_fly();
    }

    void camera_rig::set_mode(const camera_mode mode)
    {
        if (mode == mode_)
        {
            return;
        }
        framing_.reset();
        mode_ = mode;
        if (mode_ == camera_mode::free_fly)
        {
            enter_free_fly();
        }
        else
        {
            enter_follow();
        }
    }

    void camera_rig::set_follow_settings(const follow_settings& settings)
    {
        settings_ = settings;
        orbit({ 0.0f, 0.0f }); // re-clamps the orbit to the new offset's elevation
    }

    void camera_rig::set_subject(const std::optional<follow_subject>& subject)
    {
        const bool lost = subject_.has_value() && !subject.has_value();
        if (subject && subject_ && subject->target != subject_->target)
        {
            last_target_.reset(); // the springs carry the camera over to the new target from where it is
        }
        subject_ = subject;
        if (!subject_)
        {
            last_target_.reset();
        }
        if (lost && mode_ == camera_mode::follow)
        {
            set_mode(camera_mode::free_fly);
        }
    }

    void camera_rig::place(const rendering::camera& value)
    {
        camera_ = value;
        framing_.reset();
        mode_ = camera_mode::free_fly;
        enter_free_fly();
    }

    void camera_rig::set_motion(const Eigen::Vector3f& axes, const bool fast) noexcept
    {
        motion_ = axes.cwiseMax(-1.0f).cwiseMin(1.0f);
        fast_ = fast;
    }

    void camera_rig::look(const Eigen::Vector2f& pixels)
    {
        if (mode_ != camera_mode::free_fly || pixels.isZero())
        {
            return;
        }
        framing_.reset();
        yaw_ -= pixels.x() * look_radians_per_pixel;
        pitch_ = std::clamp(pitch_ - pixels.y() * look_radians_per_pixel, -maximum_pitch, maximum_pitch);
        set_free_fly_camera();
    }

    void camera_rig::adjust_speed(const float steps) noexcept
    {
        speed_ = std::clamp(speed_ * std::pow(speed_step, steps), minimum_speed, maximum_speed);
    }

    void camera_rig::orbit(const Eigen::Vector2f& pixels)
    {
        if (mode_ != camera_mode::follow && !pixels.isZero())
        {
            return;
        }
        orbit_yaw_ = std::remainder(orbit_yaw_ - pixels.x() * look_radians_per_pixel, 2.0f * std::numbers::pi_v<float>);
        const float base = elevation_of(settings_.offset);
        orbit_pitch_ = std::clamp(
            orbit_pitch_ + pixels.y() * look_radians_per_pixel, minimum_elevation - base, maximum_elevation - base);
    }

    void camera_rig::frame(const bounding_sphere& sphere)
    {
        set_mode(camera_mode::free_fly);
        framing_ = framing_motion{ .pending = sphere };
    }

    void camera_rig::advance(
        const float dt, const std::optional<Eigen::Affine3f>& target_world, const float aspect_ratio)
    {
        if (target_world)
        {
            last_target_ = *target_world;
        }
        const float step = std::max(dt, 0.0f);

        if (mode_ == camera_mode::follow)
        {
            if (!last_target_)
            {
                return; // nothing to chase yet: hold
            }
            Eigen::Vector3f eye;
            Eigen::Vector3f look_point;
            follow_goal(*last_target_, eye, look_point);
            eye_.step(eye, settings_.lag_seconds, step);
            look_.step(look_point, settings_.lag_seconds, step);
            if ((look_.position - eye_.position).squaredNorm() > 1e-8f)
            {
                camera_ = aimed(eye_.position, look_.position, camera_);
            }
            return;
        }

        if (framing_)
        {
            if (framing_->pending)
            {
                const bounding_sphere sphere = *framing_->pending;
                framing_->pending.reset();
                framing_->start = position_;
                framing_->end =
                    sphere.centre -
                    forward() * framing_distance(sphere.radius, camera_.vertical_field_of_view, aspect_ratio);
                framing_->elapsed = 0.0f;
            }
            else
            {
                framing_->elapsed += step;
            }
            const float u = std::min(framing_->elapsed / frame_duration_seconds, 1.0f);
            position_ = framing_->start + (framing_->end - framing_->start) * ease_out(u);
            if (u >= 1.0f)
            {
                framing_.reset();
            }
            set_free_fly_camera();
            return;
        }

        if (!motion_.isZero())
        {
            const Eigen::Matrix3f axes = camera_.world_from_view.linear();
            const Eigen::Vector3f direction =
                axes.col(0) * motion_.x() + Eigen::Vector3f::UnitZ() * motion_.y() - axes.col(2) * motion_.z();
            const float length = direction.norm();
            if (length > 0.0f)
            {
                position_ += direction / std::max(length, 1.0f) * speed_ * (fast_ ? fast_factor : 1.0f) * step;
                set_free_fly_camera();
            }
        }
    }

    Eigen::Vector3f camera_rig::forward() const
    {
        return -camera_.world_from_view.linear().col(2).normalized();
    }

    void camera_rig::follow_goal(const Eigen::Affine3f& target, Eigen::Vector3f& eye, Eigen::Vector3f& look_point) const
    {
        // The target's heading only: a pitching or rolling vehicle doesn't tilt the camera
        const Eigen::Vector3f heading_axis = target.linear().col(0);
        const float heading = std::atan2(heading_axis.y(), heading_axis.x());
        const Eigen::Vector3f origin = target.translation();
        const float scale = subject_ ? follow_scale(subject_->radius) : 1.0f;

        const Eigen::Vector3f& offset = settings_.offset;
        const float distance = offset.norm() * scale;
        const float azimuth = std::atan2(offset.y(), offset.x()) + orbit_yaw_ + heading;
        const float elevation = std::clamp(elevation_of(offset) + orbit_pitch_, minimum_elevation, maximum_elevation);
        eye = origin + distance * Eigen::Vector3f(
                                      std::cos(elevation) * std::cos(azimuth),
                                      std::cos(elevation) * std::sin(azimuth),
                                      std::sin(elevation));
        look_point = origin + Eigen::Vector3f::UnitZ() * settings_.look_height * scale;
    }

    void camera_rig::enter_free_fly()
    {
        const Eigen::Vector3f direction = forward();
        position_ = camera_.world_from_view.translation();
        yaw_ = std::atan2(direction.y(), direction.x());
        pitch_ = std::clamp(std::asin(std::clamp(direction.z(), -1.0f, 1.0f)), -maximum_pitch, maximum_pitch);
        // The camera stays exactly as it is; set_free_fly_camera runs at the next motion
    }

    void camera_rig::enter_follow()
    {
        const Eigen::Vector3f eye = camera_.world_from_view.translation();
        float distance = default_look_distance;
        if (last_target_)
        {
            Eigen::Vector3f goal_eye;
            Eigen::Vector3f goal_look;
            follow_goal(*last_target_, goal_eye, goal_look);
            distance = std::max((goal_look - eye).norm(), 0.1f);
        }
        eye_ = spring{ .position = eye, .velocity = Eigen::Vector3f::Zero() };
        look_ = spring{ .position = eye + forward() * distance, .velocity = Eigen::Vector3f::Zero() };
    }

    void camera_rig::set_free_fly_camera()
    {
        const Eigen::Vector3f direction(
            std::cos(pitch_) * std::cos(yaw_), std::cos(pitch_) * std::sin(yaw_), std::sin(pitch_));
        camera_ = aimed(position_, position_ + direction, camera_);
    }
} // namespace avis::visualizer::rendering
