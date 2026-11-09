#ifndef AVIS_VISUALIZER_RENDERING_CAMERA_RIG_H
#define AVIS_VISUALIZER_RENDERING_CAMERA_RIG_H

// The viewport's camera (docs/design/12-visualizer.md §5): free fly, follow and frame selection, as maths without Qt.
// ui::camera_controller maps Qt's input onto it; the frame loop owns one and advances it once per frame, with the
// followed entity's pose interpolated as that frame draws it (docs/tasks/12-visualizer.md, Open points), so the
// camera and the drawn vehicle never disagree.
//
// - Free fly: a position, a yaw and a pitch (no roll, +Z up). Motion axes are held (WASD/QE), at `speed` m/s, 4× with
//   `fast`; the mouse looks; the wheel scales the speed.
// - Follow: `follow_settings::offset` in the target's heading frame, scaled by the target's bounding radius over
//   2.5 m (clamped to 0.5–4×) and turned by the orbit angles. The eye and the point looked at each follow a
//   critically damped spring with `lag_seconds` as its smoothing time, so the chase never overshoots.
// - Frame selection: free fly, keeping the view direction, moving in 0.3 s with an ease-out to where the sphere
//   fills the view with a 1.2 margin.
// - Switching modes keeps the viewpoint: free fly starts where the follow camera is, and the follow springs start
//   from the free-fly camera.
//
// Not thread-safe: the frame loop guards it with its controls mutex.

#include "rendering/view.h"

#include "avis/scene/bounds.h"
#include "avis/scene/snapshot.h"
#include "avis/scene/types.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <chrono>
#include <cstdint>
#include <optional>

namespace avis::visualizer::rendering
{
    enum class camera_mode : std::uint8_t
    {
        free_fly,
        follow,
    };

    // visualization.camera.follow (04 §2.2)
    struct follow_settings
    {
        // Where the eye sits for a target of the reference radius: in the target's heading frame, +X forward, +Y
        // left, +Z up (metres)
        Eigen::Vector3f offset{ -8.0f, 0.0f, 3.0f };
        float lag_seconds = 0.3f; // the springs' smoothing time; 0: no lag
        float look_height = 1.0f; // the point looked at, above the target's origin, scaled like the offset

        friend bool operator==(const follow_settings&, const follow_settings&) = default;
    };

    inline constexpr float follow_reference_radius = 2.5f; // metres: a car
    inline constexpr float follow_minimum_scale = 0.5f;
    inline constexpr float follow_maximum_scale = 4.0f;

    // The follow offset's scale for a target of bounding radius `radius`: radius / 2.5 m, clamped to 0.5–4
    float follow_scale(float radius) noexcept;

    // A critically damped spring (exact over `dt`, so any frame rate gives the same path). Its angular frequency is
    // 2 / lag_seconds; lag_seconds ≤ 0 puts the position on the target.
    struct spring
    {
        Eigen::Vector3f position = Eigen::Vector3f::Zero();
        Eigen::Vector3f velocity = Eigen::Vector3f::Zero();

        void step(const Eigen::Vector3f& target, float lag_seconds, float dt) noexcept;
    };

    // What the follow camera chases: the target's drawn pose comes from the instance of `pose_instance` in the
    // snapshot, interpolated as the frame draws it
    struct follow_subject
    {
        scene::object_id target = 0;
        scene::object_id pose_instance = 0; // an instance that moves rigidly with the target (the target itself, or
                                            // its shape's first part)
        Eigen::Affine3f target_from_instance = Eigen::Affine3f::Identity(); // world(target)⁻¹ · world(instance)
        float radius = follow_reference_radius; // the target's bounding radius (08 §8.3)
    };

    // The target's world as a frame at `wall_now` draws it: the pose instance's world interpolated as extraction does
    // it (11 §3.5), times target_from_instance⁻¹. None when the snapshot has no instance of pose_instance.
    std::optional<Eigen::Affine3f> drawn_target_world(
        const scene::snapshot& snapshot, const follow_subject& subject, std::chrono::steady_clock::time_point wall_now);

    struct bounding_sphere
    {
        Eigen::Vector3f centre = Eigen::Vector3f::Zero();
        float radius = 1.0f;
    };

    inline constexpr float frame_margin = 1.2f;
    inline constexpr float frame_duration_seconds = 0.3f;
    inline constexpr float unbounded_frame_radius = 1.0f; // an entity with nothing drawn: a 2 m sphere

    // The sphere frame selection fits: around the world bounds when there are any, otherwise a 2 m sphere around
    // the entity's position; none when there's neither
    std::optional<bounding_sphere>
        framing_sphere(const std::optional<scene::aabb>& bounds, const std::optional<Eigen::Vector3f>& position);

    // How far from its centre a sphere of `radius` fills the view with frame_margin: the narrower of the vertical
    // and horizontal fields of view decides
    float framing_distance(float radius, float vertical_field_of_view, float aspect_ratio) noexcept;

    class camera_rig
    {
    public:
        // Starts in free fly at `initial`
        explicit camera_rig(const rendering::camera& initial = {}, follow_settings settings = {});

        camera_mode mode() const noexcept
        {
            return mode_;
        }

        // Keeps the viewpoint (12 §5). Ends a frame selection in progress where it is.
        void set_mode(camera_mode mode);

        const follow_settings& settings() const noexcept
        {
            return settings_;
        }

        void set_follow_settings(const follow_settings& settings);

        // The entity to follow. Losing it while following (none after one) switches to free fly at the current
        // viewpoint, as when the followed entity is deleted (12 §5); without one yet, the follow camera holds.
        void set_subject(const std::optional<follow_subject>& subject);

        const std::optional<follow_subject>& subject() const noexcept
        {
            return subject_;
        }

        // Free fly at `value` (its field of view and planes too)
        void place(const rendering::camera& value);

        // ---- free fly ----

        // The held motion axes: x right (D − A), y up (E − Q), z forward (W − S), each in [−1, 1]; `fast` is Shift
        void set_motion(const Eigen::Vector3f& axes, bool fast) noexcept;
        // Mouse look, in pixels (x right, y down); free fly only. Ends a frame selection in progress.
        void look(const Eigen::Vector2f& pixels);
        // Wheel steps (positive: faster), each × speed_step
        void adjust_speed(float steps) noexcept;

        float speed() const noexcept
        {
            return speed_;
        }

        static constexpr float look_radians_per_pixel = 0.003f;
        static constexpr float fast_factor = 4.0f;
        static constexpr float speed_step = 1.25f;
        static constexpr float minimum_speed = 0.5f; // m/s
        static constexpr float maximum_speed = 500.0f;
        static constexpr float default_speed = 10.0f;

        // ---- follow ----

        // LMB drag, in pixels; follow only. The orbit is kept while following, and across targets.
        void orbit(const Eigen::Vector2f& pixels);

        // Azimuth and elevation added to the offset's, in radians
        Eigen::Vector2f orbit_angles() const noexcept
        {
            return { orbit_yaw_, orbit_pitch_ };
        }

        // ---- frame selection ----

        // Switches to free fly and, from the next advance, moves along the view direction until `sphere` fills the
        // view (12 §5)
        void frame(const bounding_sphere& sphere);

        bool framing() const noexcept
        {
            return framing_.has_value();
        }

        // ---- per frame ----

        // Moves the camera on by `dt` seconds. `target_world` is the subject's world as this frame draws it, none when
        // it isn't drawn (the follow camera then chases the last one seen). `aspect_ratio` is the view's width /
        // height.
        void advance(float dt, const std::optional<Eigen::Affine3f>& target_world, float aspect_ratio);

        const rendering::camera& camera() const noexcept
        {
            return camera_;
        }

        // The view direction (−Z of the camera)
        Eigen::Vector3f forward() const;

    private:
        struct framing_motion
        {
            std::optional<bounding_sphere> pending; // the destination is computed by the next advance
            Eigen::Vector3f start = Eigen::Vector3f::Zero();
            Eigen::Vector3f end = Eigen::Vector3f::Zero();
            float elapsed = 0.0f;
        };

        // The follow camera's goal for `target`: the eye and the point looked at
        void follow_goal(const Eigen::Affine3f& target, Eigen::Vector3f& eye, Eigen::Vector3f& look_point) const;

        // Free fly's yaw, pitch and position from the camera as it is
        void enter_free_fly();
        // The springs from the camera as it is
        void enter_follow();
        void set_free_fly_camera();

        rendering::camera camera_;
        follow_settings settings_;
        camera_mode mode_ = camera_mode::free_fly;
        std::optional<follow_subject> subject_;

        // Free fly
        Eigen::Vector3f position_ = Eigen::Vector3f::Zero();
        float yaw_ = 0.0f; // from +X toward +Y
        float pitch_ = 0.0f; // up from the horizon
        float speed_ = default_speed;
        Eigen::Vector3f motion_ = Eigen::Vector3f::Zero();
        bool fast_ = false;
        std::optional<framing_motion> framing_;

        // Follow
        spring eye_;
        spring look_;
        float orbit_yaw_ = 0.0f;
        float orbit_pitch_ = 0.0f;
        std::optional<Eigen::Affine3f> last_target_;
    };
} // namespace avis::visualizer::rendering

#endif
