"""``avis_world.geo`` against the shared golden vectors (the same checks as task 16.1's C++ tests)."""

import math

import numpy as np
import pytest

from avis_world import geo
import make_golden_vectors

from conftest import GOLDEN_VECTORS_PATH


def _geodetic(entry: dict) -> geo.Geodetic:
    return geo.Geodetic(entry["latitude_deg"], entry["longitude_deg"], entry["height_m"])


def _longitude_difference_deg(first: float, second: float) -> float:
    return abs(math.remainder(first - second, 360.0))


def _assert_geodetic_close(actual: geo.Geodetic, expected: dict, tolerances: dict):
    angle_tolerance = tolerances["latitude_longitude_deg"]
    assert actual.latitude_deg == pytest.approx(expected["latitude_deg"], abs=angle_tolerance)
    if abs(expected["latitude_deg"]) < 90.0 - 1e-9:  # longitude is arbitrary at a pole
        assert _longitude_difference_deg(actual.longitude_deg, expected["longitude_deg"]) <= angle_tolerance
    assert actual.height_m == pytest.approx(expected["height_m"], abs=tolerances["height_m"])


def _assert_transform_close(actual: geo.RigidTransform, expected: dict, tolerances: dict):
    expected_rotation = np.array(expected["rotation_matrix"])
    assert geo.rotation_angle_between(actual.rotation, expected_rotation) <= tolerances["rotation_rad"]
    from_quaternion = geo.quaternion_to_matrix(expected["rotation_wxyz"])
    assert geo.rotation_angle_between(from_quaternion, expected_rotation) <= tolerances["rotation_rad"]
    np.testing.assert_allclose(actual.translation, expected["translation"], rtol=0, atol=tolerances["translation_m"])


# --- Golden vectors ---------------------------------------------------------------------------------


def test_golden_vectors_have_the_supported_format(golden_vectors):
    assert golden_vectors["format_version"] == 1


def test_geodetic_to_ecef(golden_vectors):
    tolerances = golden_vectors["tolerances"]
    for vector in golden_vectors["geodetic_ecef"]["vectors"]:
        ecef = geo.to_ecef(_geodetic(vector["geodetic"]))
        np.testing.assert_allclose(ecef, vector["ecef"], rtol=0, atol=tolerances["ecef_m"], err_msg=vector["name"])


def test_ecef_to_geodetic(golden_vectors):
    tolerances = golden_vectors["tolerances"]
    for vector in golden_vectors["geodetic_ecef"]["vectors"]:
        _assert_geodetic_close(geo.to_geodetic(vector["ecef"]), vector["geodetic"], tolerances)


def test_cells(golden_vectors):
    for vector in golden_vectors["cells"]["vectors"]:
        cell = geo.CellId.containing(_geodetic(vector["geodetic"]), vector["level"])
        assert (cell.level, cell.x, cell.y) == (vector["level"], vector["x"], vector["y"]), vector["point"]
        assert cell.value == vector["value"]
        assert f"{cell.value:016x}" == vector["value_hex"]
        assert cell.to_string() == vector["string"]
        assert geo.CellId.from_string(vector["string"]) == cell
        assert geo.CellId.from_xyz(vector["level"], vector["x"], vector["y"]) == cell
        if vector["parent"] is None:
            with pytest.raises(ValueError):
                cell.parent()
        else:
            assert cell.parent().to_string() == vector["parent"]
        if vector["children"] is None:
            with pytest.raises(ValueError):
                cell.children()
        else:
            assert [child.to_string() for child in cell.children()] == vector["children"]


def test_tile_corners(golden_vectors):
    tolerance = golden_vectors["tolerances"]["tile_corner_m"]
    for vector in golden_vectors["tile_corners"]["vectors"]:
        corners = geo.tile_corners_ecef(geo.CellId.from_string(vector["tile"]))
        np.testing.assert_allclose(corners, vector["corners_ecef"], rtol=0, atol=tolerance, err_msg=vector["tile"])


def test_anchor_frames(golden_vectors):
    tolerances = golden_vectors["tolerances"]
    for vector in golden_vectors["anchor_frames"]["vectors"]:
        anchor = geo.CellId.from_string(vector["anchor"])
        _assert_geodetic_close(geo.cell_centre_geodetic(anchor), vector["centre_geodetic"], tolerances)
        _assert_transform_close(geo.anchor_frame(anchor), vector, tolerances)


def test_anchor_to_run(golden_vectors):
    tolerances = golden_vectors["tolerances"]
    for vector in golden_vectors["anchor_to_run"]["vectors"]:
        transform = geo.anchor_to_run(
            geo.CellId.from_string(vector["anchor"]), geo.CellId.from_string(vector["run_anchor"])
        )
        _assert_transform_close(transform, vector, tolerances)
        np.testing.assert_allclose(
            transform.apply(vector["probe_in_anchor"]),
            vector["probe_in_run"],
            rtol=0,
            atol=tolerances["translation_m"],
        )


def test_owning_tiles(golden_vectors):
    for vector in golden_vectors["owning_tiles"]["vectors"]:
        anchor = geo.CellId.from_string(vector["anchor"])
        tile = geo.owning_tile(vector["point_in_anchor"], anchor)
        assert tile.to_string() == vector["tile"], vector["kind"]


def test_headings(golden_vectors):
    tolerances = golden_vectors["tolerances"]
    for vector in golden_vectors["headings"]["yaw_to_heading"]:
        assert geo.yaw_to_heading_deg(vector["yaw_rad"]) == pytest.approx(
            vector["heading_deg"], abs=tolerances["heading_deg"]
        )
    for vector in golden_vectors["headings"]["heading_to_yaw"]:
        assert geo.heading_deg_to_yaw(vector["heading_deg"]) == pytest.approx(
            vector["yaw_rad"], abs=tolerances["yaw_rad"]
        )


def test_epoch_shifts(golden_vectors):
    tolerances = golden_vectors["tolerances"]
    for vector in golden_vectors["epoch_shifts"]["vectors"]:
        shifted = geo.shift_epoch(
            _geodetic(vector["geodetic"]), vector["from_epoch"], vector["to_epoch"], vector["plate"]
        )
        np.testing.assert_allclose(
            geo.to_ecef(shifted), vector["shifted_ecef"], rtol=0, atol=tolerances["epoch_shift_m"]
        )


def test_regenerating_the_golden_vectors_gives_the_same_file():
    checked_in = GOLDEN_VECTORS_PATH.read_text(encoding="utf-8")
    assert make_golden_vectors.render_document() == checked_in


# --- Properties -------------------------------------------------------------------------------------

KARLSRUHE = geo.Geodetic(49.0069, 8.4037, 115.0)


def test_geodetic_round_trip_at_many_points():
    rng = np.random.default_rng(7)
    for _ in range(500):
        point = geo.Geodetic(rng.uniform(-90.0, 90.0), rng.uniform(-180.0, 180.0), rng.uniform(-500.0, 20_000.0))
        back = geo.to_geodetic(geo.to_ecef(point))
        assert back.latitude_deg == pytest.approx(point.latitude_deg, abs=1e-10)
        assert back.height_m == pytest.approx(point.height_m, abs=1e-5)
        if abs(point.latitude_deg) < 89.9:
            assert _longitude_difference_deg(back.longitude_deg, point.longitude_deg) < 1e-10


def test_enu_basis_is_a_rotation():
    basis = geo.enu_basis(KARLSRUHE)
    np.testing.assert_allclose(basis.T @ basis, np.eye(3), atol=1e-15)
    assert np.linalg.det(basis) == pytest.approx(1.0, abs=1e-15)


def test_a_parent_is_a_shift_away():
    cell = geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL)
    parent = cell.parent()
    assert parent.morton == cell.morton >> 2
    assert parent.level == cell.level - 1
    assert cell.ancestor(geo.ANCHOR_LEVEL).morton == cell.morton >> 8
    assert all(child.parent() == cell for child in cell.children())
    assert cell.ancestor(geo.ANCHOR_LEVEL).contains(cell)
    assert not cell.contains(cell.ancestor(geo.ANCHOR_LEVEL))


def test_cell_string_round_trip_and_level_bounds():
    for level in (0, 1, 16, 20, geo.MAX_LEVEL):
        cell = geo.CellId.containing(KARLSRUHE, level)
        assert geo.CellId.from_string(cell.to_string()) == cell
        assert geo.CellId(cell.value) == cell
    with pytest.raises(ValueError):
        geo.CellId.from_xyz(geo.MAX_LEVEL + 1, 0, 0)
    with pytest.raises(ValueError):
        geo.CellId.from_xyz(3, 8, 0)
    with pytest.raises(ValueError):
        geo.CellId.from_string("16/1/2/3")
    with pytest.raises(ValueError):
        geo.CellId.from_string("16/-1/2")
    with pytest.raises(ValueError):
        geo.CellId((2 << geo.LEVEL_SHIFT) | (1 << 4))  # a Morton bit above level 2


def test_cells_order_by_level_then_along_the_curve():
    cells = sorted(
        [geo.CellId.from_xyz(2, 1, 1), geo.CellId.from_xyz(1, 1, 0), geo.CellId.from_xyz(2, 0, 3)]
    )
    assert [cell.to_string() for cell in cells] == ["1/1/0", "2/1/1", "2/0/3"]


def test_neighbouring_anchor_frames_differ_by_about_five_thousandths_of_a_degree():
    anchor = geo.CellId.containing(KARLSRUHE, geo.ANCHOR_LEVEL)
    east = geo.CellId.from_xyz(geo.ANCHOR_LEVEL, anchor.x + 1, anchor.y)
    angle = math.degrees(
        geo.rotation_angle_between(geo.anchor_frame(anchor).rotation, geo.anchor_frame(east).rotation)
    )
    assert angle == pytest.approx(0.005, abs=0.001)


def test_anchor_to_run_and_back_is_the_identity():
    anchor = geo.CellId.containing(KARLSRUHE, geo.ANCHOR_LEVEL)
    other = geo.CellId.from_xyz(geo.ANCHOR_LEVEL, anchor.x + 2, anchor.y - 1)
    round_trip = geo.anchor_to_run(other, anchor) @ geo.anchor_to_run(anchor, other)
    np.testing.assert_allclose(round_trip.rotation, np.eye(3), rtol=0, atol=1e-12)
    np.testing.assert_allclose(round_trip.translation, np.zeros(3), rtol=0, atol=1e-9)
    assert geo.rotation_angle_between(geo.anchor_to_run(anchor, anchor).rotation, np.eye(3)) == 0.0


def test_anchor_frame_rejects_other_levels():
    with pytest.raises(ValueError):
        geo.anchor_frame(geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL))


def test_neighbours_share_bit_identical_corners_and_borders():
    tile = geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL)
    east = geo.CellId.from_xyz(tile.level, tile.x + 1, tile.y)
    south = geo.CellId.from_xyz(tile.level, tile.x, tile.y + 1)
    corners = geo.tile_corners_ecef(tile)
    east_corners = geo.tile_corners_ecef(east)
    south_corners = geo.tile_corners_ecef(south)
    # South-east and north-east of the tile are the east neighbour's south-west and north-west.
    assert np.array_equal(corners[1], east_corners[0]) and np.array_equal(corners[2], east_corners[3])
    # South-west and south-east of the tile are the south neighbour's north-west and north-east.
    assert np.array_equal(corners[0], south_corners[3]) and np.array_equal(corners[1], south_corners[2])
    _, tile_east, _, tile_south = geo.tile_border_planes(tile)
    east_west, _, _, _ = geo.tile_border_planes(east)
    _, _, south_north, _ = geo.tile_border_planes(south)
    assert np.array_equal(tile_east.normal, east_west.normal) and np.array_equal(tile_east.point, east_west.point)
    assert np.array_equal(tile_south.normal, south_north.normal)


def _owns(tile: geo.CellId, point_ecef) -> bool:
    west, east, north, south = geo.tile_border_planes(tile)
    return (
        west.signed_distance(point_ecef) <= 0.0
        and east.signed_distance(point_ecef) > 0.0
        and north.signed_distance(point_ecef) >= 0.0
        and south.signed_distance(point_ecef) < 0.0
    )


def test_every_point_near_a_border_has_exactly_one_owner():
    anchor = geo.CellId.containing(KARLSRUHE, geo.ANCHOR_LEVEL)
    centre_tile = geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL)
    frame = geo.anchor_frame(anchor)
    north_west = frame.inverse().apply(geo.tile_corners_ecef(centre_tile)[3])
    rng = np.random.default_rng(11)
    neighbours = [
        geo.CellId.from_xyz(geo.LEAF_LEVEL, centre_tile.x + dx, centre_tile.y + dy)
        for dx in (-1, 0, 1)
        for dy in (-1, 0, 1)
    ]
    for _ in range(400):
        offset = rng.uniform(-0.05, 0.05, size=3) * np.array([1.0, 1.0, 100.0])
        point = north_west + offset
        point_ecef = frame.apply(point)
        owner = geo.owning_tile(point, anchor)
        assert owner in neighbours
        owners = [tile for tile in neighbours if _owns(tile, point_ecef)]
        assert owners == [owner]


def test_a_corner_is_owned_by_the_tile_it_is_the_north_west_corner_of():
    tile = geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL)
    assert geo.owning_tile_ecef(geo.tile_corners_ecef(tile)[3]) == tile


def test_owning_tile_agrees_with_containing_away_from_borders():
    tile = geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL)
    centre = geo.cell_centre_geodetic(tile)
    assert geo.owning_tile_ecef(geo.to_ecef(centre)) == tile


def test_headings_follow_the_compass():
    assert geo.yaw_to_heading_deg(0.0) == 90.0  # facing east
    assert geo.yaw_to_heading_deg(math.pi / 2.0) == 0.0  # facing north
    assert geo.yaw_to_heading_deg(-math.pi / 2.0) == 180.0
    for heading in (0.0, 12.5, 90.0, 181.0, 359.0):
        assert geo.yaw_to_heading_deg(geo.heading_deg_to_yaw(heading)) == pytest.approx(heading, abs=1e-12)
    assert -math.pi < geo.heading_deg_to_yaw(270.0) <= math.pi


def test_karlsruhe_moves_north_east_with_the_eurasian_plate():
    ecef = geo.to_ecef(KARLSRUHE)
    velocity_enu = geo.enu_basis(KARLSRUHE).T @ geo.plate_velocity_ecef(ecef)
    # Central Europe moves about 2 cm/yr east and 1.5 cm/yr north in ITRF2020.
    assert velocity_enu[0] == pytest.approx(0.019, abs=0.002)
    assert velocity_enu[1] == pytest.approx(0.0155, abs=0.002)
    assert abs(velocity_enu[2]) < 1e-3
    unchanged = geo.shift_epoch(KARLSRUHE, 2020.0, 2020.0)
    np.testing.assert_allclose(geo.to_ecef(unchanged), ecef, atol=1e-9)
    with pytest.raises(ValueError):
        geo.shift_epoch(KARLSRUHE, 2010.0, 2020.0, plate="atlantis")


def test_run_frame():
    tile = geo.CellId.containing(KARLSRUHE, geo.LEAF_LEVEL)
    run_frame = geo.make_run_frame(tile)
    assert run_frame.anchor == tile.ancestor(geo.ANCHOR_LEVEL)
    assert run_frame.datum == geo.Datum(geo.Realisation.itrf2020, 2020.0)
    assert geo.distance_from_run_anchor([3000.0, 4000.0, 50.0]) == pytest.approx(5000.0)
    with pytest.raises(ValueError):
        geo.make_run_frame(tile.ancestor(geo.CATALOGUE_LEVEL))
