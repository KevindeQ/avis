// The camera's maths and picking (docs/tasks/12-visualizer.md §12.12, docs/design/12-visualizer.md §5): the follow
// spring, the follow offset's scale, frame selection, mode switches that keep the viewpoint, the follow target's
// drawn pose, and a pick on a label helper selecting its owner. CPU only: rendering::camera_rig is Qt-free, and the
// pick runs through the simulation loop as the camera controller's select command does.

#include "loading/font_atlas_loading.h"
#include "rendering/camera_rig.h"
#include "rendering/view.h"
#include "representation/font_atlas.h"
#include "representation/representation_system.h"
#include "simulation/demo_scene.h"
#include "simulation/gui_sink.h"
#include "simulation/simulation_command.h"
#include "simulation/simulation_thread.h"

#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/scene.h"
#include "avis/scene/snapshot.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

using avis::result;
using Catch::Approx;
namespace rendering = avis::visualizer::rendering;
namespace representation = avis::visualizer::representation;
namespace scene = avis::scene;
namespace simulation = avis::visualizer::simulation;
using namespace avis::scene::components;
using namespace std::chrono_literals;

namespace
{
    constexpr float degrees = std::numbers::pi_v<float> / 180.0f;
    constexpr float frame_seconds = 1.0f / 60.0f;

    bool same_view(const rendering::camera& left, const rendering::camera& right, const float tolerance = 1e-4f)
    {
        return left.world_from_view.matrix().isApprox(right.world_from_view.matrix(), tolerance) &&
               left.vertical_field_of_view == right.vertical_field_of_view;
    }

    Eigen::Vector3f eye_of(const rendering::camera& value)
    {
        return value.world_from_view.translation();
    }

    // A target at `position`, heading along +X turned by `heading`
    Eigen::Affine3f target_at(const Eigen::Vector3f& position, const float heading = 0.0f)
    {
        Eigen::Affine3f world = Eigen::Affine3f::Identity();
        world.translate(position).rotate(Eigen::AngleAxisf(heading, Eigen::Vector3f::UnitZ()));
        return world;
    }

    rendering::follow_subject subject(const float radius = rendering::follow_reference_radius)
    {
        return { .target = 1, .pose_instance = 1, .radius = radius };
    }

    // A rig following `target` until it has caught up
    rendering::camera_rig settled_follower(const Eigen::Affine3f& target, const float radius)
    {
        rendering::camera_rig rig{ rendering::look_at({ 0, -20, 10 }, { 0, 0, 0 }, Eigen::Vector3f::UnitZ()) };
        rig.set_subject(subject(radius));
        rig.set_mode(rendering::camera_mode::follow);
        for (int frame = 0; frame < 600; ++frame)
        {
            rig.advance(frame_seconds, target, 16.0f / 9.0f);
        }
        return rig;
    }

    class quiet_sink final : public simulation::gui_sink
    {
    public:
        void tree_changed(std::vector<scene::tree_change>) override {}
        void selected_entity_changed(std::optional<scene::reflected_entity>) override {}
        void statistics_changed(
            const scene::scene_statistics&, const representation::representation_statistics&) override
        {}
        void follow_target_changed(const simulation::follow_target& target) override
        {
            follows.push_back(target);
        }
        void stale_changed(std::vector<representation::stale_change>) override {}
        void status_changed(const simulation::simulation_status&) override {}

        std::vector<simulation::follow_target> follows;
    };
} // namespace

TEST_CASE("camera rig: the follow spring converges without overshoot", "[visualizer][unit]")
{
    const Eigen::Vector3f goal{ 0.0f, 0.0f, 0.0f };
    rendering::spring spring{ .position = { 10.0f, -4.0f, 2.0f }, .velocity = Eigen::Vector3f::Zero() };
    const float lag = 0.3f;

    float previous = spring.position.norm();
    for (int frame = 0; frame < 180; ++frame) // 3 s at 60 Hz
    {
        spring.step(goal, lag, frame_seconds);
        const float distance = spring.position.norm();
        CHECK(distance <= previous); // monotonic: it never swings past the goal and back
        CHECK(spring.position.x() >= 0.0f); // never crosses the goal on any axis
        CHECK(spring.position.y() <= 0.0f);
        CHECK(spring.position.z() >= 0.0f);
        previous = distance;
    }
    CHECK(previous < 1e-3f);

    // Exact over dt: one step of 0.1 s is ten of 0.01 s
    rendering::spring coarse{ .position = { 5.0f, 0.0f, 0.0f }, .velocity = { -2.0f, 1.0f, 0.0f } };
    rendering::spring fine = coarse;
    coarse.step(goal, lag, 0.1f);
    for (int step = 0; step < 10; ++step)
    {
        fine.step(goal, lag, 0.01f);
    }
    CHECK(coarse.position.isApprox(fine.position, 1e-4f));
    CHECK(coarse.velocity.isApprox(fine.velocity, 1e-4f));

    // No lag: on the goal at once
    rendering::spring snapped{ .position = { 1.0f, 2.0f, 3.0f }, .velocity = Eigen::Vector3f::Zero() };
    snapped.step(goal, 0.0f, frame_seconds);
    CHECK(snapped.position == goal);
}

TEST_CASE("camera rig: the follow offset scales by 0.5-4x with the target's radius", "[visualizer][unit]")
{
    CHECK(rendering::follow_scale(0.5f) == Approx(0.5f)); // 0.2, clamped
    CHECK(rendering::follow_scale(1.25f) == Approx(0.5f));
    CHECK(rendering::follow_scale(2.5f) == Approx(1.0f));
    CHECK(rendering::follow_scale(5.0f) == Approx(2.0f));
    CHECK(rendering::follow_scale(10.0f) == Approx(4.0f));
    CHECK(rendering::follow_scale(40.0f) == Approx(4.0f)); // 16, clamped

    // The settled eye sits at the scaled offset in the target's heading frame
    const rendering::follow_settings settings;
    const Eigen::Vector3f origin{ 30.0f, 10.0f, 0.0f };
    const float heading = 90.0f * degrees; // facing +Y: the offset's −X (behind) is −Y
    for (const auto& [radius, scale] :
         { std::pair{ 0.25f, 0.5f }, std::pair{ 2.5f, 1.0f }, std::pair{ 7.5f, 3.0f }, std::pair{ 25.0f, 4.0f } })
    {
        CAPTURE(radius);
        const rendering::camera_rig rig = settled_follower(target_at(origin, heading), radius);
        const Eigen::Vector3f expected =
            origin + scale * Eigen::Vector3f{ -settings.offset.y(), settings.offset.x(), settings.offset.z() };
        CHECK(eye_of(rig.camera()).isApprox(expected, 1e-3f));
        // Looking at the point above the target
        const Eigen::Vector3f look = origin + Eigen::Vector3f::UnitZ() * settings.look_height * scale;
        CHECK(rig.forward().isApprox((look - expected).normalized(), 1e-3f));
    }
}

TEST_CASE("camera rig: frame selection fits the sphere and keeps the view direction", "[visualizer][unit]")
{
    // 60° vertical: the sphere's radius × 1.2 over sin(30°)
    CHECK(rendering::framing_distance(5.0f, 60.0f * degrees, 16.0f / 9.0f) == Approx(12.0f));
    // A tall view: the horizontal field of view is the narrower one
    const float horizontal = 2.0f * std::atan(std::tan(30.0f * degrees) * 0.5f);
    CHECK(rendering::framing_distance(5.0f, 60.0f * degrees, 0.5f) == Approx(6.0f / std::sin(0.5f * horizontal)));

    // The sphere: around the bounds, or 2 m across around a position when nothing is drawn
    scene::aabb box;
    box.extend(Eigen::Vector3f{ -1.0f, -2.0f, 0.0f });
    box.extend(Eigen::Vector3f{ 3.0f, 2.0f, 2.0f });
    const std::optional<rendering::bounding_sphere> around = rendering::framing_sphere(box, Eigen::Vector3f::Zero());
    REQUIRE(around);
    CHECK(around->centre.isApprox(Eigen::Vector3f{ 1.0f, 0.0f, 1.0f }));
    CHECK(around->radius == Approx(3.0f));
    const std::optional<rendering::bounding_sphere> bare =
        rendering::framing_sphere(std::nullopt, Eigen::Vector3f{ 4.0f, 5.0f, 6.0f });
    REQUIRE(bare);
    CHECK(bare->centre == Eigen::Vector3f{ 4.0f, 5.0f, 6.0f });
    CHECK(bare->radius == Approx(1.0f));
    CHECK_FALSE(rendering::framing_sphere(scene::aabb{}, std::nullopt));

    // From following: frame selection switches to free fly, and moves along the view direction in 0.3 s
    rendering::camera_rig rig = settled_follower(target_at({ 0, 0, 0 }), 2.5f);
    const Eigen::Vector3f direction = rig.forward();
    const Eigen::Vector3f start = eye_of(rig.camera());
    const rendering::bounding_sphere sphere{ .centre = { 40.0f, -12.0f, 3.0f }, .radius = 5.0f };
    rig.frame(sphere);
    CHECK(rig.mode() == rendering::camera_mode::free_fly);
    CHECK(eye_of(rig.camera()).isApprox(start)); // nothing moves before the next frame

    const float aspect = 16.0f / 9.0f;
    const Eigen::Vector3f end = sphere.centre - direction * 12.0f;
    rig.advance(frame_seconds, std::nullopt, aspect); // the first frame fixes the destination, at the start
    CHECK(eye_of(rig.camera()).isApprox(start, 1e-4f));
    rig.advance(0.15f, std::nullopt, aspect); // half-way in time: 1 − 0.5³ of the way with the ease-out
    CHECK(eye_of(rig.camera()).isApprox(start + (end - start) * 0.875f, 1e-4f));
    CHECK(rig.framing());
    rig.advance(0.15f, std::nullopt, aspect);
    CHECK_FALSE(rig.framing());
    CHECK(eye_of(rig.camera()).isApprox(end, 1e-4f));
    CHECK(rig.forward().isApprox(direction, 1e-4f));
    CHECK((sphere.centre - eye_of(rig.camera())).norm() == Approx(12.0f));
}

TEST_CASE("camera rig: switching modes keeps the viewpoint", "[visualizer][unit]")
{
    const rendering::camera start = rendering::look_at({ -30, 5, 12 }, { 0, 0, 0 }, Eigen::Vector3f::UnitZ());
    rendering::camera_rig rig{ start };
    rig.set_subject(subject());
    const Eigen::Affine3f target = target_at({ 20, 20, 0 }, 0.5f);
    rig.advance(frame_seconds, target, 1.5f); // free fly: the target is only remembered
    CHECK(same_view(rig.camera(), start));

    SECTION("free fly to follow")
    {
        rig.set_mode(rendering::camera_mode::follow);
        CHECK(same_view(rig.camera(), start));
        rig.advance(0.0f, target, 1.5f); // a frame with no time passed draws the same view
        CHECK(same_view(rig.camera(), start));
        // Then it moves toward the follow position, and gets there
        rig.advance(frame_seconds, target, 1.5f);
        CHECK_FALSE(same_view(rig.camera(), start));
    }

    SECTION("follow to free fly")
    {
        rig.set_mode(rendering::camera_mode::follow);
        for (int frame = 0; frame < 30; ++frame)
        {
            rig.advance(frame_seconds, target, 1.5f); // mid-chase, not settled
        }
        const rendering::camera chasing = rig.camera();
        rig.set_mode(rendering::camera_mode::free_fly);
        CHECK(same_view(rig.camera(), chasing));
        rig.advance(frame_seconds, target, 1.5f); // nothing held: it stays
        CHECK(same_view(rig.camera(), chasing));
        rig.look({ 0.0f, 0.0f }); // nor does an empty look
        CHECK(same_view(rig.camera(), chasing));
    }

    SECTION("losing the followed entity switches to free fly where the camera is")
    {
        rig.set_mode(rendering::camera_mode::follow);
        for (int frame = 0; frame < 30; ++frame)
        {
            rig.advance(frame_seconds, target, 1.5f);
        }
        const rendering::camera chasing = rig.camera();
        rig.set_subject(std::nullopt);
        CHECK(rig.mode() == rendering::camera_mode::free_fly);
        CHECK(same_view(rig.camera(), chasing));
    }

    SECTION("following before there's a target holds")
    {
        rendering::camera_rig waiting{ start };
        waiting.set_mode(rendering::camera_mode::follow);
        waiting.advance(frame_seconds, std::nullopt, 1.5f);
        CHECK(waiting.mode() == rendering::camera_mode::follow);
        CHECK(same_view(waiting.camera(), start));
    }
}

TEST_CASE("camera rig: free fly moves, looks and changes speed", "[visualizer][unit]")
{
    rendering::camera_rig rig{ rendering::look_at({ 0, 0, 2 }, { 10, 0, 2 }, Eigen::Vector3f::UnitZ()) };
    rig.set_motion({ 0.0f, 0.0f, 1.0f }, false); // W
    rig.advance(1.0f, std::nullopt, 1.0f);
    CHECK(eye_of(rig.camera()).isApprox(Eigen::Vector3f{ rendering::camera_rig::default_speed, 0.0f, 2.0f }, 1e-4f));

    rig.set_motion({ 0.0f, 1.0f, 0.0f }, true); // E with Shift: up, 4×
    rig.advance(0.5f, std::nullopt, 1.0f);
    CHECK(eye_of(rig.camera()).z() == Approx(2.0f + 0.5f * 4.0f * rendering::camera_rig::default_speed));

    rig.adjust_speed(2.0f);
    CHECK(rig.speed() == Approx(rendering::camera_rig::default_speed * 1.5625f));
    rig.adjust_speed(-100.0f);
    CHECK(rig.speed() == Approx(rendering::camera_rig::minimum_speed));

    // The mouse turns right and down; the pitch stops short of straight down
    rig.set_motion(Eigen::Vector3f::Zero(), false);
    rig.look({ 90.0f * degrees / rendering::camera_rig::look_radians_per_pixel, 0.0f });
    CHECK(rig.forward().isApprox(Eigen::Vector3f{ 0.0f, -1.0f, 0.0f }, 1e-4f));
    rig.look({ 0.0f, 1e6f });
    CHECK(rig.forward().z() == Approx(-std::sin(89.0f * degrees)));

    // Orbiting is follow-only
    rig.orbit({ 100.0f, 50.0f });
    CHECK(rig.orbit_angles().isZero());
}

TEST_CASE("camera rig: the orbit turns the follow offset and is kept", "[visualizer][unit]")
{
    const Eigen::Affine3f target = target_at({ 0, 0, 0 });
    rendering::camera_rig rig = settled_follower(target, 2.5f);
    const float quarter = 90.0f * degrees / rendering::camera_rig::look_radians_per_pixel;
    rig.orbit({ -quarter, 0.0f }); // a quarter turn's drag to the left: round to the target's right (−Y)
    for (int frame = 0; frame < 600; ++frame)
    {
        rig.advance(frame_seconds, target, 1.0f);
    }
    // A quarter turn: from behind (−X) to the side
    const Eigen::Vector3f eye = eye_of(rig.camera());
    CHECK(std::abs(eye.x()) < 1e-2f);
    CHECK(std::abs(eye.y()) == Approx(8.0f).margin(1e-2f));
    CHECK(eye.z() == Approx(3.0f).margin(1e-2f));

    // The orbit stays across a new target, and the elevation is clamped short of overhead
    rig.set_subject(rendering::follow_subject{ .target = 2, .pose_instance = 2 });
    CHECK(rig.orbit_angles().x() == Approx(90.0f * degrees));
    rig.orbit({ 0.0f, 1e6f });
    for (int frame = 0; frame < 600; ++frame)
    {
        rig.advance(frame_seconds, target, 1.0f);
    }
    const Eigen::Vector3f high = eye_of(rig.camera());
    CHECK(std::asin(high.z() / high.norm()) == Approx(85.0f * degrees).margin(1e-3f));
}

TEST_CASE("camera rig: the target's pose as the frame draws it", "[visualizer][unit]")
{
    const auto wall_base = std::chrono::steady_clock::time_point{ 1h };
    scene::snapshot snapshot;
    snapshot.time_previous = 0ms;
    snapshot.time_current = 100ms;
    snapshot.anchor = { .t_base = 0ms, .wall_base = wall_base, .rate = 1.0 };

    // The pose instance is the target's shape part: 1 m ahead of it and scaled
    scene::render_instance other;
    other.object_id = 3;
    scene::render_instance part;
    part.object_id = 7;
    Eigen::Affine3f target_from_part = Eigen::Affine3f::Identity();
    target_from_part.translate(Eigen::Vector3f{ 1.0f, 0.0f, 0.0f }).scale(Eigen::Vector3f{ 4.0f, 2.0f, 1.5f });
    part.world_previous = (target_at({ 0, 0, 0 }) * target_from_part).matrix();
    part.world_current = (target_at({ 10, 0, 0 }) * target_from_part).matrix();
    scene::render_instance second_primitive = part;
    second_primitive.submesh = 1;
    snapshot.instances = { other, part, second_primitive };

    const rendering::follow_subject followed{ .target = 5,
                                              .pose_instance = 7,
                                              .target_from_instance = target_from_part };
    const std::optional<Eigen::Affine3f> halfway = rendering::drawn_target_world(snapshot, followed, wall_base + 50ms);
    REQUIRE(halfway);
    CHECK(halfway->matrix().isApprox(target_at({ 5, 0, 0 }).matrix(), 1e-5f));
    const std::optional<Eigen::Affine3f> later = rendering::drawn_target_world(snapshot, followed, wall_base + 1s);
    REQUIRE(later);
    CHECK(later->matrix().isApprox(target_at({ 10, 0, 0 }).matrix(), 1e-5f));

    CHECK_FALSE(
        rendering::drawn_target_world(
            snapshot, rendering::follow_subject{ .target = 5, .pose_instance = 4 }, wall_base));
    CHECK_FALSE(rendering::drawn_target_world(snapshot, rendering::follow_subject{}, wall_base));
}

TEST_CASE(
    "picking: a pick on a label helper selects its owner, and the follow target has its drawn pose",
    "[visualizer][unit]")
{
    using simulation::demo_scene;
    using simulation::simulation_loop;

    scene::asset_cache assets;
    scene::snapshot_buffer snapshots;
    quiet_sink sink;
    result<representation::font_atlas> atlas =
        avis::visualizer::loading::load_font_atlas(std::filesystem::path{ AVIS_TEST_FONT_DIRECTORY } / "labels", 1.0f);
    REQUIRE(atlas);
    result<std::unique_ptr<representation::representation_system>> created =
        representation::representation_system::create(
            assets, { .font = std::make_shared<const representation::font_atlas>(std::move(*atlas)) });
    REQUIRE(created);
    std::unique_ptr<representation::representation_system> system = std::move(*created);

    simulation::simulation_settings settings;
    settings.demo_scene = true;
    simulation_loop::clock::time_point now{ 1h };
    std::optional<simulation_loop> loop;
    loop.emplace(assets, snapshots, sink, settings, now, system.get());
    loop->handle(simulation::set_category_labels{ .category = scene::entity_category::vehicle, .enabled = true }, now);
    loop->update(now);
    now += demo_scene::tick_interval;
    loop->update(now);

    scene::scene& world = loop->scene();
    const scene::entity ego = *world.find(demo_scene::ego_vehicle_id);

    // The ego's label helper: screen-aligned, representing the ego
    std::optional<scene::object_id> label_id;
    for (const auto [helper, link, options, who] : world.registry().view<represents, render_options, identity>().each())
    {
        if (link.owner == ego && options.flags.count(scene::instance_flags::screen_aligned) != 0)
        {
            label_id = who.id;
        }
    }
    REQUIRE(label_id);
    CHECK(*label_id != demo_scene::ego_vehicle_id);

    // The camera controller posts the picked id as is; the loop resolves it with scene::find and selection_target
    loop->handle(simulation::select_entity{ .id = *label_id }, now);
    CHECK(loop->presentation().selected == demo_scene::ego_vehicle_id);
    loop->handle(simulation::clear_selection{}, now); // an empty pick
    CHECK(loop->presentation().selected == 0);

    // The follow target is the primary vehicle, read through its shape's first part
    REQUIRE_FALSE(sink.follows.empty());
    const simulation::follow_target& target = sink.follows.back();
    CHECK(target.id == demo_scene::ego_vehicle_id);
    const std::span<const scene::entity> parts = system->parts(ego);
    REQUIRE_FALSE(parts.empty());
    CHECK(target.pose_instance == world.registry().get<identity>(parts.front()).id);
    CHECK(target.target_from_instance.matrix().isApprox(world.relative_transform(ego, parts.front()).matrix()));
    REQUIRE(target.bounds);

    // From the snapshot, at the end of the tick, the drawn pose is the ego's world
    const scene::snapshot_reference reference = snapshots.acquire();
    REQUIRE(reference);
    const std::optional<Eigen::Affine3f> drawn = rendering::drawn_target_world(
        *reference,
        { .target = target.id,
          .pose_instance = target.pose_instance,
          .target_from_instance = target.target_from_instance },
        reference->anchor.wall_base + 1h);
    REQUIRE(drawn);
    CHECK(drawn->matrix().isApprox(world.world(ego).matrix(), 1e-4f));
}
