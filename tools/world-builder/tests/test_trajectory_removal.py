"""Trajectory, removal of what moves, actors, routes and spawns (task 18.5, 04b §4, §5, 04a §7)."""

from pathlib import Path

import numpy as np
import pytest

from avis_world.actors import measure_height_offsets
from avis_world.geo import ANCHOR_LEVEL, CellId, anchor_frame, quaternion_to_matrix, to_geodetic, yaw_to_heading_deg
from avis_world.plan import make_plan, parse_configuration
from avis_world.removal import CARVED, IN_BOX, TIMELESS, CarvingSettings, SweepRays, carve
from avis_world.routes import RECORDED_DRIVE
from avis_world.stages import BuildContext
from conftest import REPOSITORY_ROOT
from scenes import CAR, POLE, ROAD, Scene, box, frame_time, pose, sweep_time, write_scene

FIXTURE = REPOSITORY_ROOT / "tests" / "data" / "dataset" / "straight_drive"
LIDAR_ORIGIN = np.array([0.0, 0.0, 1.8])


def run(pack: Path, stages=("time_sync", "calibration", "deskew", "trajectory", "dynamic_removal", "actors"),
        methods=("boxes", "free_space"), tmp_path: Path | None = None) -> BuildContext:
    configuration = parse_configuration({
        "avis_pipeline": 1, "source": {"pack": str(pack)}, "rig": {"lidars": ["velodyne"]},
        "stages": {"deskew": {"point_time": "instantaneous"}, "dynamic_removal": {"methods": list(methods)}},
    }, base=Path("."), name="test")
    plan = make_plan(configuration)
    context = BuildContext(recording=plan.recording, plan=plan, output=Path("unused"))
    for name in stages:
        stage = plan.stage(name)
        assert stage.error is None, stage.error
        if not stage.skipped:
            stage.make().run(context)
    return context


def fused_reasons(context) -> dict:
    """The removal reason of each fused point, by its position in the pack's geo frame (to 1 mm)."""
    removal = context.results["dynamic_removal"]
    geo = context.results["trajectory"].geo_to_working.inverse().apply(removal.fused.positions)
    return {tuple(round(float(v), 3) for v in position): int(reason) for position, reason in zip(geo, removal.fused_removed)}


def geo_to_ecef_of(context):
    return context.recording.geo_frame_to_ecef()


# --- the trajectory, on the sequence fixture of task 18.2


@pytest.fixture(scope="module")
def fixture_context():
    return run(FIXTURE)


def test_the_trajectory_is_in_the_anchor_frame_of_the_start_cell(fixture_context):
    trajectory = fixture_context.results["trajectory"]
    geo_to_ecef = geo_to_ecef_of(fixture_context)
    start = to_geodetic(geo_to_ecef.apply([0.0, 0.0, 0.0]))
    assert trajectory.anchor == CellId.containing(start, ANCHOR_LEVEL)
    assert len(trajectory) == 19 and trajectory.quality.tolist() == [1] * 19
    # Every pose is the same ECEF point as in the pack
    working_to_ecef = anchor_frame(trajectory.anchor)
    expected = geo_to_ecef.apply(np.column_stack([[f for f in range(20) if f != 7], np.zeros(19), np.zeros(19)]))
    assert np.abs(working_to_ecef.apply(trajectory.positions) - expected).max() < 1e-6
    assert trajectory.gaps == [] and fixture_context.warnings == []
    assert trajectory.driven_distance() == pytest.approx(19.0, abs=1e-6)


def test_pose_at_interpolates_and_bridges_a_short_gap(fixture_context):
    trajectory = fixture_context.results["trajectory"]
    middle = trajectory.pose_at(frame_time(7))  # frame 7 has no pose: between 6 and 8
    assert np.allclose(middle.translation, (trajectory.positions[6] + trajectory.positions[7]) / 2, atol=1e-9)
    assert trajectory.pose_at(frame_time(19) + 40_000_000) is not None  # held just after the last pose
    assert trajectory.pose_at(frame_time(19) + 60_000_000) is None
    assert trajectory.pose_at(frame_time(0) - 60_000_000) is None


def test_recorded_drive_follows_the_driven_path(fixture_context):
    trajectory = fixture_context.results["trajectory"]
    (route,) = fixture_context.results["routes"]
    assert route.name == RECORDED_DRIVE and route.anchor == trajectory.anchor
    assert route.length() == pytest.approx(trajectory.driven_distance(), rel=0.01)
    assert len(route.points) == 11  # every 2 m over 19 m, and the end
    assert np.allclose(route.points[0], trajectory.positions[0]) and np.allclose(route.points[-1], trajectory.positions[-1])
    assert np.allclose(route.speed_hints_mps, 10.0, atol=1e-6)
    assert [pose.time_ns for pose in route.timed] == trajectory.times_ns.tolist()
    (spawn,) = fixture_context.results["spawns"]
    assert (spawn.name, spawn.on_route, spawn.at_m) == ("start", RECORDED_DRIVE, 0.0)


def test_the_fixtures_boxes_become_actors(fixture_context):
    actors = fixture_context.results["actors"]
    (recorded,) = actors.recorded
    (stationary,) = actors.stationary
    assert (recorded.track_id, recorded.class_id, len(recorded.samples)) == (2, CAR, 20)
    assert [sample.time_ns for sample in recorded.samples] == [frame_time(f) for f in range(20)]
    assert recorded.travel_m == pytest.approx(19.0, abs=1e-6)
    geo_to_ecef = geo_to_ecef_of(fixture_context)
    first = anchor_frame(recorded.anchor).apply(recorded.samples[0].position)
    assert np.abs(first - geo_to_ecef.apply([8.0, 0.0, 0.8])).max() < 1e-6
    assert stationary.track_id == 1
    assert np.abs(anchor_frame(stationary.anchor).apply(stationary.position) - geo_to_ecef.apply([12.0, 3.5, 0.8])).max() < 1e-6
    # Facing north in the pack: about 90° of yaw in the anchor frame, a hair off from the frames' rotation
    forward = quaternion_to_matrix(stationary.rotation)[:, 0]
    assert yaw_to_heading_deg(float(np.arctan2(forward[1], forward[0]))) == pytest.approx(0.0, abs=0.01)
    settings = fixture_context.settings["actors"]
    assert settings["stationary_travel_m"] == 1.0 and (settings["recorded"], settings["stationary"]) == (1, 1)


def test_height_offsets_are_measured_on_the_ground_below(fixture_context):
    actors = fixture_context.results["actors"]
    stationary = actors.stationary[0]
    bottom = stationary.position[2] - 0.8
    measure_height_offsets(actors, lambda anchor, point: bottom - 0.05)
    assert stationary.height_offset == pytest.approx(0.05, abs=1e-6) and not stationary.height_offset_large
    measure_height_offsets(actors, lambda anchor, point: bottom + 0.2)
    assert stationary.height_offset == pytest.approx(-0.2, abs=1e-6) and stationary.height_offset_large
    measure_height_offsets(actors, lambda anchor, point: None)
    assert stationary.height_offset == 0.0


def test_the_fixtures_wall_stays_except_where_the_car_ahead_reaches_it(fixture_context):
    removal = fixture_context.results["dynamic_removal"]
    assert len(removal.sweeps) == 20 and removal.skipped_sweeps == 0
    # The car ahead reaches the wall from frame 15: 5 columns × 3 rings of each sweep are in its box
    statistics = fixture_context.settings["dynamic_removal"]["statistics"]
    assert statistics["sweep_points"] == {"points": 1280, "in_box": 75, "carved": 0}
    assert [int(np.count_nonzero(sweep.removed)) for sweep in removal.sweeps] == [0] * 15 + [15] * 5


# --- removal by boxes


def box_scene() -> Scene:
    scene = Scene(frames=10)
    scene.objects = [
        box(1, (12.0, 3.5, 0.8)),  # parked
        box(2, (5.0, -3.0, 0.8), dynamic=True),  # driving east at 5 m/s
        box(3, (8.0, 8.0, 2.0), class_id=POLE, extent=(0.3, 0.3, 4.0)),  # not movable
        box(4, (20.0, 6.0, 0.8), dynamic=True),  # "dynamic" but only jitters: parked
    ]
    scene.tracks = {
        2: {frame: pose((5.0 + 0.5 * frame, -3.0, 0.8)) for frame in range(10)},
        4: {frame: pose((20.0 + 0.1 * (frame % 2), 6.0, 0.8)) for frame in range(10)},
    }
    for frame in range(10):
        moving_x = 5.0 + 0.5 * frame + 0.015  # the car's centre at the sweep's time (3 ms after the frame)
        scene.sweeps[frame] = np.array([
            [12.0, 3.5, 1.0],  # in the parked car
            [moving_x + 1.0, -3.0, 1.2],  # in the moving car
            [moving_x, -3.0, 0.05],  # the road under it (below the ground clearance)
            [moving_x + 2.25 + 0.4, -3.0, 1.0],  # just beyond the box and its margin
            [8.0, 8.0, 2.0],  # in the pole's box
            [20.0, 6.0, 1.0],  # in the jittering car
        ])
    scene.fused = (np.array([[12.0, 3.5, 0.5], [12.0, 6.0, 0.5], [7.0, -3.0, 1.0]]), np.array([CAR, ROAD, CAR]))
    return scene


@pytest.fixture(scope="module")
def box_context(tmp_path_factory):
    return run(write_scene(tmp_path_factory.mktemp("boxes") / "boxes", box_scene()), methods=("boxes",))


def test_points_in_movable_boxes_are_removed_at_the_sweeps_time(box_context):
    removal = box_context.results["dynamic_removal"]
    for sweep in removal.sweeps:
        assert sweep.removed.tolist() == [IN_BOX, IN_BOX, 0, 0, 0, IN_BOX]


def test_fused_points_are_tested_against_every_box(box_context):
    removal = box_context.results["dynamic_removal"]
    # In the parked car; outside every box; where the moving car was at some time
    assert fused_reasons(box_context) == {(12.0, 3.5, 0.5): IN_BOX, (12.0, 6.0, 0.5): 0, (7.0, -3.0, 1.0): IN_BOX}
    assert box_context.settings["dynamic_removal"]["boxes"] == {"margin_m": 0.2, "ground_clearance_m": 0.1}


def test_a_moving_box_becomes_a_recorded_actor_and_a_parked_one_a_stationary_actor(box_context):
    actors = box_context.results["actors"]
    assert [actor.track_id for actor in actors.recorded] == [2]
    assert [actor.track_id for actor in actors.stationary] == [1, 4]
    moving = actors.recorded[0]
    assert len(moving.samples) == 10 and moving.travel_m == pytest.approx(4.5, abs=1e-6)
    times = [sample.time_ns for sample in moving.samples]
    assert times == sorted(times) and len(set(times)) == 10
    for sample in moving.samples:
        assert np.linalg.norm(sample.rotation) == pytest.approx(1.0, abs=1e-12)


def test_the_movable_classes_can_be_configured(tmp_path):
    pack = write_scene(tmp_path / "boxes", box_scene())
    configuration = parse_configuration({
        "avis_pipeline": 1, "source": {"pack": str(pack)},
        "stages": {"dynamic_removal": {"methods": ["boxes"], "movable_classes": ["person"]}}}, base=Path("."), name="test")
    plan = make_plan(configuration)
    context = BuildContext(recording=plan.recording, plan=plan, output=tmp_path)
    for name in ("trajectory", "dynamic_removal", "actors"):
        plan.stage(name).make().run(context)
    assert all(not sweep.removed.any() for sweep in context.results["dynamic_removal"].sweeps)
    assert context.results["actors"].recorded == [] and context.results["actors"].stationary == []

    configuration = parse_configuration({
        "avis_pipeline": 1, "source": {"pack": str(pack)},
        "stages": {"dynamic_removal": {"movable_classes": ["dragon"]}}}, base=Path("."), name="test")
    assert "dragon" in make_plan(configuration).stage("dynamic_removal").error


# --- free-space carving


A = np.array([10.05, 0.05, 1.05])
B = np.array([10.05, 5.05, 1.05])
C = np.array([6.05, -4.05, 1.05])
D = A + 0.02  # in A's voxel, but road


def through(point, factor):
    """A return on the ray from the lidar through ``point``, ``factor`` times as far."""
    return LIDAR_ORIGIN + factor * (point - LIDAR_ORIGIN)


def carving_scene() -> Scene:
    scene = Scene(frames=3)
    scene.sweeps = {
        0: np.array([A, B, through(C, 2.0), through(C, 2.1)]),
        1: np.array([through(A, 2.0), through(A, 2.1), through(B, 2.0), through(C, 2.2)]),
        2: np.array([through(A, 2.05), C]),
    }
    scene.fused = (np.array([A, B, C, D]), np.array([POLE, POLE, POLE, ROAD]))
    return scene


@pytest.fixture(scope="module")
def carving_context(tmp_path_factory):
    return run(write_scene(tmp_path_factory.mktemp("carving") / "carving", carving_scene()), methods=("free_space",))


def test_a_point_seen_through_by_three_later_rays_from_two_sweeps_is_carved(carving_context):
    sweeps = carving_context.results["dynamic_removal"].sweeps
    assert sweeps[0].removed[0] == CARVED  # A: two rays of sweep 1, one of sweep 2
    assert sweeps[0].removed[1] == 0  # B: one ray


def test_only_later_rays_carve_a_sweeps_point(carving_context):
    sweeps = carving_context.results["dynamic_removal"].sweeps
    assert sweeps[2].removed[1] == 0  # C: three rays, but from earlier sweeps


def test_every_ray_carves_a_fused_point_but_not_the_ground(carving_context):
    assert fused_reasons(carving_context) == {
        tuple(A): CARVED, tuple(B): 0, tuple(C): CARVED, tuple(round(float(v), 3) for v in D): 0}
    settings = carving_context.settings["dynamic_removal"]["free_space"]
    assert (settings["min_rays"], settings["min_sweeps"], settings["voxel_m"]) == (3, 2, 0.1)
    assert settings["kept"] == "fused points of ground classes"


def test_carving_counts_rays_and_sweeps():
    origin = LIDAR_ORIGIN
    sweeps = [SweepRays(1, origin, np.array([through(A, 2.0)])), SweepRays(2, origin, np.array([through(A, 2.0), through(A, 2.1)])),
              SweepRays(3, origin, np.array([through(A, 2.0)]))]
    points = np.array([A, A, A, B])
    times = np.array([0, 2, TIMELESS, 0], dtype=np.int64)
    transient, rays, seen_by = carve(points, times, sweeps)
    assert rays.tolist() == [4, 1, 4, 0] and seen_by.tolist() == [3, 1, 3, 0]
    assert transient.tolist() == [True, False, True, False]
    # The ray stops short of its return: the surface it hit isn't carved
    transient, rays, _ = carve(np.array([through(A, 2.0)]), np.array([TIMELESS]), sweeps)
    assert rays.tolist() == [0]
    # Beyond the maximum range nothing is carved
    transient, rays, _ = carve(points[:1], times[:1], sweeps, CarvingSettings(max_range_m=5.0))
    assert rays.tolist() == [0]


def test_carving_doesnt_depend_on_the_tile_size():
    rng = np.random.default_rng(7)
    points = rng.uniform([-30, -30, 0], [30, 30, 3], size=(2000, 3))
    times = rng.integers(0, 5, size=2000).astype(np.int64)
    sweeps = [SweepRays(t, np.array([0.0, 0.0, 1.8]), rng.uniform([-40, -40, 0], [40, 40, 3], size=(3000, 3))) for t in range(6)]
    first = carve(points, times, sweeps, CarvingSettings(tile_size_m=25.6))
    second = carve(points, times, sweeps, CarvingSettings(tile_size_m=7.0, max_samples=50_000))
    for a, b in zip(first, second):
        assert np.array_equal(a, b)
    assert first[0].any()


# --- gaps


def test_a_gap_over_half_a_second_gives_a_warning_and_isnt_interpolated(tmp_path):
    scene = Scene(frames=20, positions=[(float(f), 0.0, 0.0) for f in range(20)], pose_frames=[0, 1, 2, 3, 10, 11, 12])
    scene.sweeps = {frame: np.array([[30.0, 0.0, 1.0]]) for frame in range(20)}
    context = run(write_scene(tmp_path / "gap", scene), stages=("trajectory", "dynamic_removal"), methods=("free_space",))
    trajectory = context.results["trajectory"]
    assert trajectory.gaps == [(frame_time(3), frame_time(10))]
    assert any("no pose for 0.70 s" in warning for warning in context.warnings)
    assert trajectory.pose_at(frame_time(5)) is None
    removal = context.results["dynamic_removal"]
    # Sweeps 3 to 9 fall in the gap and 13 to 19 after the last pose (12 is held, 3 ms after it)
    assert removal.skipped_sweeps == 14
    assert [s.time_ns for s in removal.sweeps] == [sweep_time(f) for f in (0, 1, 2, 10, 11, 12)]


def test_rotations_are_slerped(tmp_path):
    scene = Scene(frames=2, positions=[(0.0, 0.0, 0.0), (1.0, 0.0, 0.0)], yaws=[0.0, np.pi / 2])
    context = run(write_scene(tmp_path / "turn", scene), stages=("trajectory",))
    trajectory = context.results["trajectory"]
    start, middle = trajectory.pose_at(frame_time(0)), trajectory.pose_at(frame_time(0) + 50_000_000)
    relative = start.rotation.T @ middle.rotation
    assert np.degrees(np.arctan2(relative[1, 0], relative[0, 0])) == pytest.approx(45.0, abs=1e-6)


def test_a_vehicle_that_never_moves_has_no_route(carving_context):
    assert carving_context.results["routes"] == [] and carving_context.results["spawns"] == []
    assert any("no recorded_drive route" in warning for warning in carving_context.warnings)
