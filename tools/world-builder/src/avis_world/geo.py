"""The Python twin of ``avis::geo`` (04a §2-§4).

Frames, the datum, quadtree cell ids, anchor frames, tile corners and borders, yaw and heading, and
the epoch shift. Both implementations are checked against the same golden vectors in
``tests/data/geo/golden_vectors.json``, so the world builder and the run-time side can't drift apart.

Conventions (04a §2):
- Geodetic coordinates on the WGS84 ellipsoid (ITRF2020, epoch 2020.0), ellipsoidal heights, degrees.
- Every Cartesian frame is right-handed, z up, in metres. Working frames are ENU (x east, y north).
- Yaw is counter-clockwise about z from east; a compass heading is clockwise from north, in degrees.

Quadtree (04a §3): the Web Mercator tiling (EPSG:3857, ``z/x/y``, ``y`` growing southwards). A cell id
is a 64-bit integer with the level in the top 5 bits and the Morton-interleaved ``x`` and ``y`` in the
low ``2 * level`` bits: bit ``2i + 1`` is bit ``i`` of ``x``, bit ``2i`` is bit ``i`` of ``y``. So a
parent is a shift away and ids order by level first, then along the Z curve.

Only numpy is used. Map projections (pyproj) belong at the boundary, in adapters, never here.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from enum import IntEnum
import math

import numpy as np

# --- WGS84 ------------------------------------------------------------------------------------------

WGS84_SEMI_MAJOR_AXIS_M = 6_378_137.0
WGS84_FLATTENING = 1.0 / 298.257223563
WGS84_SEMI_MINOR_AXIS_M = WGS84_SEMI_MAJOR_AXIS_M * (1.0 - WGS84_FLATTENING)
WGS84_ECCENTRICITY_SQUARED = WGS84_FLATTENING * (2.0 - WGS84_FLATTENING)

# --- Quadtree levels (04a §3.2, D-260) --------------------------------------------------------------

CATALOGUE_LEVEL = 14
ANCHOR_LEVEL = 16
COARSEST_LOD_LEVEL = 17
FINEST_LOD_LEVEL = 19
LEAF_LEVEL = 20
MAX_LEVEL = 29  # 5 level bits above 2 * 29 = 58 Morton bits

LEVEL_SHIFT = 59
MORTON_MASK = (1 << LEVEL_SHIFT) - 1

# The latitude where the Web Mercator square ends: atan(sinh(pi)).
MERCATOR_MAX_LATITUDE_DEG = math.degrees(math.atan(math.sinh(math.pi)))

# --- Distance warning (04a §2.3) --------------------------------------------------------------------

RUN_FRAME_WARNING_DISTANCE_M = 10_000.0


# =====================================================================================================
# Geodetic coordinates and the datum
# =====================================================================================================


@dataclass(frozen=True)
class Geodetic:
    """A point on or above the WGS84 ellipsoid: degrees and ellipsoidal metres."""

    latitude_deg: float
    longitude_deg: float
    height_m: float = 0.0


class Realisation(IntEnum):
    """The terrestrial reference frame a datum is realised in."""

    itrf2020 = 1


@dataclass(frozen=True)
class Datum:
    """The realisation and the epoch (decimal year) coordinates are given in (04a §2.1)."""

    realisation: Realisation = Realisation.itrf2020
    epoch: float = 2020.0


DEFAULT_DATUM = Datum()


def to_ecef(point: Geodetic) -> np.ndarray:
    """Geodetic → ECEF, metres."""
    latitude = math.radians(point.latitude_deg)
    longitude = math.radians(point.longitude_deg)
    sin_latitude = math.sin(latitude)
    cos_latitude = math.cos(latitude)
    prime_vertical_radius = WGS84_SEMI_MAJOR_AXIS_M / math.sqrt(1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude**2)
    horizontal = (prime_vertical_radius + point.height_m) * cos_latitude
    return np.array(
        [
            horizontal * math.cos(longitude),
            horizontal * math.sin(longitude),
            (prime_vertical_radius * (1.0 - WGS84_ECCENTRICITY_SQUARED) + point.height_m) * sin_latitude,
        ],
        dtype=np.float64,
    )


def to_geodetic(ecef) -> Geodetic:
    """ECEF → geodetic, by fixed-point iteration on the latitude.

    The iteration ``latitude = atan2(z + e² N sin(latitude), p)`` converges to well below 0.1 mm
    everywhere, also at the poles (``p = 0``) and the centre of the Earth is the only point it can't
    handle (it returns latitude 0 there).
    """
    x, y, z = (float(value) for value in ecef)
    longitude = math.atan2(y, x)
    horizontal = math.hypot(x, y)

    latitude = math.atan2(z, horizontal * (1.0 - WGS84_ECCENTRICITY_SQUARED))
    for _ in range(32):
        sin_latitude = math.sin(latitude)
        prime_vertical_radius = WGS84_SEMI_MAJOR_AXIS_M / math.sqrt(
            1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude**2
        )
        next_latitude = math.atan2(z + WGS84_ECCENTRICITY_SQUARED * prime_vertical_radius * sin_latitude, horizontal)
        if next_latitude == latitude:
            break
        latitude = next_latitude

    sin_latitude = math.sin(latitude)
    cos_latitude = math.cos(latitude)
    prime_vertical_radius = WGS84_SEMI_MAJOR_AXIS_M / math.sqrt(1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude**2)
    # Projecting onto the normal is stable at every latitude, unlike p / cos(latitude) - N.
    height = horizontal * cos_latitude + z * sin_latitude - prime_vertical_radius * (
        1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude**2
    )
    return Geodetic(math.degrees(latitude), math.degrees(longitude), height)


def enu_basis(point: Geodetic) -> np.ndarray:
    """The ENU axes at a point as the columns of a 3 × 3 matrix in ECEF (ENU → ECEF rotation)."""
    latitude = math.radians(point.latitude_deg)
    longitude = math.radians(point.longitude_deg)
    sin_latitude = math.sin(latitude)
    cos_latitude = math.cos(latitude)
    sin_longitude = math.sin(longitude)
    cos_longitude = math.cos(longitude)
    east = [-sin_longitude, cos_longitude, 0.0]
    north = [-sin_latitude * cos_longitude, -sin_latitude * sin_longitude, cos_latitude]
    up = [cos_latitude * cos_longitude, cos_latitude * sin_longitude, sin_latitude]
    return np.array([east, north, up], dtype=np.float64).T


def up_direction(point: Geodetic) -> np.ndarray:
    """The ellipsoid normal at a point, in ECEF."""
    return enu_basis(point)[:, 2].copy()


# =====================================================================================================
# Rigid transforms
# =====================================================================================================


@dataclass(frozen=True)
class RigidTransform:
    """``x ↦ rotation · x + translation``, in ``f64``. The rotation is a proper orthonormal 3 × 3 matrix."""

    rotation: np.ndarray = field(default_factory=lambda: np.eye(3))
    translation: np.ndarray = field(default_factory=lambda: np.zeros(3))

    @staticmethod
    def identity() -> RigidTransform:
        return RigidTransform(np.eye(3), np.zeros(3))

    @staticmethod
    def from_quaternion(quaternion_wxyz, translation) -> RigidTransform:
        return RigidTransform(quaternion_to_matrix(quaternion_wxyz), np.asarray(translation, dtype=np.float64))

    def quaternion(self) -> np.ndarray:
        """The rotation as a unit quaternion ``(w, x, y, z)`` with ``w ≥ 0``."""
        return matrix_to_quaternion(self.rotation)

    def apply(self, points) -> np.ndarray:
        """Transforms one point (shape ``(3,)``) or many (shape ``(n, 3)``)."""
        points = np.asarray(points, dtype=np.float64)
        return points @ self.rotation.T + self.translation

    def apply_direction(self, directions) -> np.ndarray:
        directions = np.asarray(directions, dtype=np.float64)
        return directions @ self.rotation.T

    def inverse(self) -> RigidTransform:
        rotation_transposed = self.rotation.T
        return RigidTransform(rotation_transposed, -(rotation_transposed @ self.translation))

    def __matmul__(self, other: RigidTransform) -> RigidTransform:
        """``(self @ other).apply(x) == self.apply(other.apply(x))``."""
        return RigidTransform(self.rotation @ other.rotation, self.rotation @ other.translation + self.translation)


def quaternion_to_matrix(quaternion_wxyz) -> np.ndarray:
    w, x, y, z = (float(value) for value in quaternion_wxyz)
    norm = math.sqrt(w * w + x * x + y * y + z * z)
    w, x, y, z = w / norm, x / norm, y / norm, z / norm
    return np.array(
        [
            [1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - w * z), 2.0 * (x * z + w * y)],
            [2.0 * (x * y + w * z), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z - w * x)],
            [2.0 * (x * z - w * y), 2.0 * (y * z + w * x), 1.0 - 2.0 * (x * x + y * y)],
        ],
        dtype=np.float64,
    )


def matrix_to_quaternion(rotation) -> np.ndarray:
    """Shepperd's method: picks the largest of ``w, x, y, z`` to divide by. The result has ``w ≥ 0``."""
    m = np.asarray(rotation, dtype=np.float64)
    trace = m[0, 0] + m[1, 1] + m[2, 2]
    if trace > 0.0:
        s = 2.0 * math.sqrt(1.0 + trace)
        quaternion = [0.25 * s, (m[2, 1] - m[1, 2]) / s, (m[0, 2] - m[2, 0]) / s, (m[1, 0] - m[0, 1]) / s]
    elif m[0, 0] > m[1, 1] and m[0, 0] > m[2, 2]:
        s = 2.0 * math.sqrt(1.0 + m[0, 0] - m[1, 1] - m[2, 2])
        quaternion = [(m[2, 1] - m[1, 2]) / s, 0.25 * s, (m[0, 1] + m[1, 0]) / s, (m[0, 2] + m[2, 0]) / s]
    elif m[1, 1] > m[2, 2]:
        s = 2.0 * math.sqrt(1.0 + m[1, 1] - m[0, 0] - m[2, 2])
        quaternion = [(m[0, 2] - m[2, 0]) / s, (m[0, 1] + m[1, 0]) / s, 0.25 * s, (m[1, 2] + m[2, 1]) / s]
    else:
        s = 2.0 * math.sqrt(1.0 + m[2, 2] - m[0, 0] - m[1, 1])
        quaternion = [(m[1, 0] - m[0, 1]) / s, (m[0, 2] + m[2, 0]) / s, (m[1, 2] + m[2, 1]) / s, 0.25 * s]
    result = np.array(quaternion, dtype=np.float64)
    result /= np.linalg.norm(result)
    if result[0] < 0.0:
        result = -result
    return result


def slerp(first, second, fraction: float) -> np.ndarray:
    """Spherical interpolation between unit quaternions ``(w, x, y, z)``, along the shorter arc."""
    first = np.asarray(first, dtype=np.float64)
    second = np.asarray(second, dtype=np.float64)
    dot = float(np.dot(first, second))
    if dot < 0.0:
        second, dot = -second, -dot
    if dot > 0.9995:
        result = first + fraction * (second - first)
    else:
        angle = math.acos(dot)
        result = (math.sin((1.0 - fraction) * angle) * first + math.sin(fraction * angle) * second) / math.sin(angle)
    return result / np.linalg.norm(result)


def rotation_angle_between(first: np.ndarray, second: np.ndarray) -> float:
    """The angle in radians of the rotation that takes ``first`` to ``second`` (both 3 × 3)."""
    relative = np.asarray(first).T @ np.asarray(second)
    cosine = (np.trace(relative) - 1.0) / 2.0
    sine = np.linalg.norm([relative[2, 1] - relative[1, 2], relative[0, 2] - relative[2, 0], relative[1, 0] - relative[0, 1]]) / 2.0
    return math.atan2(sine, cosine)


# =====================================================================================================
# Cell ids
# =====================================================================================================


def _spread_bits(value: int) -> int:
    """Moves bit ``i`` of a 29-bit value to bit ``2i``."""
    result = 0
    bit = 0
    while value:
        result |= (value & 1) << (2 * bit)
        value >>= 1
        bit += 1
    return result


def _compact_bits(value: int) -> int:
    """The inverse of ``_spread_bits``: collects the even bits."""
    result = 0
    bit = 0
    while value:
        result |= (value & 1) << bit
        value >>= 2
        bit += 1
    return result


@dataclass(frozen=True, order=True)
class CellId:
    """A Web Mercator quadtree cell (04a §3.3). Ordered by ``value``: by level, then Morton order."""

    value: int

    def __post_init__(self):
        level = self.value >> LEVEL_SHIFT
        if not 0 <= self.value < (1 << 64) or level > MAX_LEVEL:
            raise ValueError(f"not a cell id: {self.value:#x}")
        if (self.value & MORTON_MASK) >> (2 * level):
            raise ValueError(f"cell id {self.value:#x} has Morton bits above its level {level}")

    @staticmethod
    def from_xyz(level: int, x: int, y: int) -> CellId:
        if not 0 <= level <= MAX_LEVEL:
            raise ValueError(f"cell level {level} is outside 0..{MAX_LEVEL}")
        side = 1 << level
        if not (0 <= x < side and 0 <= y < side):
            raise ValueError(f"cell {level}/{x}/{y} is outside the level's 0..{side - 1}")
        return CellId((level << LEVEL_SHIFT) | (_spread_bits(x) << 1) | _spread_bits(y))

    @staticmethod
    def containing(point: Geodetic, level: int) -> CellId:
        """The cell whose Web Mercator square contains the point; half-open, like ``floor``.

        Latitudes beyond the Mercator square are clamped to its edge rows; longitude 180° is -180°.
        """
        x_fraction, y_fraction = mercator_fractions(point)
        side = 1 << level
        x = min(max(math.floor(x_fraction * side), 0), side - 1)
        y = min(max(math.floor(y_fraction * side), 0), side - 1)
        return CellId.from_xyz(level, x, y)

    @staticmethod
    def from_string(text: str) -> CellId:
        parts = text.strip().split("/")
        if len(parts) != 3 or not all(part.isdigit() for part in parts):
            raise ValueError(f"not a cell id string (z/x/y): {text!r}")
        return CellId.from_xyz(int(parts[0]), int(parts[1]), int(parts[2]))

    @property
    def level(self) -> int:
        return self.value >> LEVEL_SHIFT

    @property
    def morton(self) -> int:
        return self.value & MORTON_MASK

    @property
    def x(self) -> int:
        return _compact_bits(self.morton >> 1)

    @property
    def y(self) -> int:
        return _compact_bits(self.morton)

    def parent(self) -> CellId:
        if self.level == 0:
            raise ValueError("the level-0 cell has no parent")
        return CellId(((self.level - 1) << LEVEL_SHIFT) | (self.morton >> 2))

    def ancestor(self, level: int) -> CellId:
        if not 0 <= level <= self.level:
            raise ValueError(f"level {level} is not an ancestor level of {self}")
        return CellId((level << LEVEL_SHIFT) | (self.morton >> (2 * (self.level - level))))

    def children(self) -> tuple[CellId, CellId, CellId, CellId]:
        """The four children in id order: (x0, y0), (x0, y1), (x1, y0), (x1, y1)."""
        if self.level == MAX_LEVEL:
            raise ValueError(f"cells at level {MAX_LEVEL} have no children")
        base = ((self.level + 1) << LEVEL_SHIFT) | (self.morton << 2)
        return (CellId(base), CellId(base | 1), CellId(base | 2), CellId(base | 3))

    def contains(self, other: CellId) -> bool:
        return other.level >= self.level and other.ancestor(self.level) == self

    def to_string(self) -> str:
        return f"{self.level}/{self.x}/{self.y}"

    def __str__(self) -> str:
        return self.to_string()

    def __repr__(self) -> str:
        return f"CellId({self.to_string()})"


def mercator_fractions(point: Geodetic) -> tuple[float, float]:
    """The point's position on the Web Mercator square as fractions in [0, 1]: x east, y south."""
    longitude = ((point.longitude_deg + 180.0) % 360.0) - 180.0
    latitude = min(max(point.latitude_deg, -MERCATOR_MAX_LATITUDE_DEG), MERCATOR_MAX_LATITUDE_DEG)
    x_fraction = (longitude + 180.0) / 360.0
    y_fraction = (1.0 - math.asinh(math.tan(math.radians(latitude))) / math.pi) / 2.0
    return x_fraction, y_fraction


def grid_corner_geodetic(level: int, x: float, y: float) -> Geodetic:
    """The geodetic position (height 0) of a grid position on the level's Mercator square.

    Integer ``x`` and ``y`` in ``0..2^level`` are cell corners; the corner ``(x, y)`` is the
    north-west corner of cell ``(x, y)``.
    """
    side = float(1 << level)
    longitude = x / side * 360.0 - 180.0
    latitude = math.degrees(math.atan(math.sinh(math.pi * (1.0 - 2.0 * y / side))))
    return Geodetic(latitude, longitude, 0.0)


def cell_centre_geodetic(cell: CellId) -> Geodetic:
    """The centre of the cell's Mercator square, on the ellipsoid."""
    return grid_corner_geodetic(cell.level, cell.x + 0.5, cell.y + 0.5)


def _grid_corner_ecef(level: int, x: int, y: int) -> np.ndarray:
    side = 1 << level
    return to_ecef(grid_corner_geodetic(level, x % side, y))


def tile_corners_ecef(tile: CellId) -> np.ndarray:
    """The cell's corners on the ellipsoid in ``f64`` ECEF, shape ``(4, 3)``.

    Order: south-west, south-east, north-east, north-west (counter-clockwise seen from above). Each
    corner depends only on its grid position, so neighbouring cells share bit-identical corners.
    """
    level, x, y = tile.level, tile.x, tile.y
    return np.array(
        [
            _grid_corner_ecef(level, x, y + 1),
            _grid_corner_ecef(level, x + 1, y + 1),
            _grid_corner_ecef(level, x + 1, y),
            _grid_corner_ecef(level, x, y),
        ]
    )


# =====================================================================================================
# Border planes and tile ownership (04a §3.5)
# =====================================================================================================


@dataclass(frozen=True)
class BorderPlane:
    """The vertical plane through an edge's two corners that contains the up direction at its midpoint.

    ``signed_distance`` is positive on the side the normal points to: west of a meridian edge, south
    of a parallel edge. Each edge is built from its corners in one fixed order (north to south, west
    to east), so the two cells sharing an edge use the same plane bit for bit.
    """

    point: np.ndarray
    normal: np.ndarray

    def signed_distance(self, point_ecef) -> float:
        return float(np.dot(self.normal, np.asarray(point_ecef, dtype=np.float64) - self.point))


def _border_plane(first: np.ndarray, second: np.ndarray) -> BorderPlane:
    midpoint_up = up_direction(to_geodetic((first + second) * 0.5))
    normal = np.cross(second - first, midpoint_up)
    return BorderPlane(first, normal / np.linalg.norm(normal))


def meridian_border(level: int, x: int, y: int) -> BorderPlane:
    """The edge of column ``x`` between rows ``y`` and ``y + 1``: the west edge of cell ``(x, y)``."""
    return _border_plane(_grid_corner_ecef(level, x, y), _grid_corner_ecef(level, x, y + 1))


def parallel_border(level: int, x: int, y: int) -> BorderPlane:
    """The edge of row ``y`` between columns ``x`` and ``x + 1``: the north edge of cell ``(x, y)``."""
    return _border_plane(_grid_corner_ecef(level, x, y), _grid_corner_ecef(level, x + 1, y))


def tile_border_planes(tile: CellId) -> tuple[BorderPlane, BorderPlane, BorderPlane, BorderPlane]:
    """The tile's west, east, north and south border planes."""
    level, x, y = tile.level, tile.x, tile.y
    return (
        meridian_border(level, x, y),
        meridian_border(level, x + 1, y),
        parallel_border(level, x, y),
        parallel_border(level, x, y + 1),
    )


def owning_tile_ecef(point_ecef, level: int = LEAF_LEVEL) -> CellId:
    """The tile that owns an ECEF point under the border rule of 04a §3.5.

    A tile owns the points on its west and north borders and up to, not including, its east and south
    borders (the same half-open rule as ``CellId.containing``). The column is decided first, by the
    meridian planes, then the row, by the parallel planes of that column, so every point has exactly
    one owner.
    """
    point_ecef = np.asarray(point_ecef, dtype=np.float64)
    guess = CellId.containing(to_geodetic(point_ecef), level)
    side = 1 << level
    x = guess.x
    y = guess.y

    for _ in range(side):
        # West border: on it or east of it (distance ≤ 0, the normal points west).
        if meridian_border(level, x, y).signed_distance(point_ecef) > 0.0:
            x = (x - 1) % side
        # East border: strictly west of it.
        elif meridian_border(level, x + 1, y).signed_distance(point_ecef) <= 0.0:
            x = (x + 1) % side
        else:
            break

    for _ in range(side):
        # North border: on it or south of it (the normal points south).
        if y > 0 and parallel_border(level, x, y).signed_distance(point_ecef) < 0.0:
            y -= 1
        # South border: strictly north of it.
        elif y < side - 1 and parallel_border(level, x, y + 1).signed_distance(point_ecef) >= 0.0:
            y += 1
        else:
            break

    return CellId.from_xyz(level, x, y)


def owning_tile(point_in_anchor, anchor: CellId, level: int = LEAF_LEVEL) -> CellId:
    """The tile that owns a point given in an anchor frame (04a §3.5)."""
    return owning_tile_ecef(anchor_frame(anchor).apply(point_in_anchor), level)


# =====================================================================================================
# Anchor frames and the run frame (04a §2.3, §3.4)
# =====================================================================================================


def _require_anchor(cell: CellId) -> None:
    if cell.level != ANCHOR_LEVEL:
        raise ValueError(f"{cell} is not an anchor cell (level {ANCHOR_LEVEL})")


def anchor_frame(anchor: CellId) -> RigidTransform:
    """The anchor's ENU frame → ECEF: ENU at the anchor cell's centre, on the ellipsoid."""
    _require_anchor(anchor)
    centre = cell_centre_geodetic(anchor)
    return RigidTransform(enu_basis(centre), to_ecef(centre))


def anchor_to_run(anchor: CellId, run_anchor: CellId) -> RigidTransform:
    """Anchor frame → run frame (the run anchor's ENU frame)."""
    to_run = anchor_frame(run_anchor)
    from_anchor = anchor_frame(anchor)
    rotation_transposed = to_run.rotation.T
    return RigidTransform(
        rotation_transposed @ from_anchor.rotation,
        rotation_transposed @ (from_anchor.translation - to_run.translation),
    )


def geodetic_to_anchor(point: Geodetic, anchor: CellId) -> np.ndarray:
    return anchor_frame(anchor).inverse().apply(to_ecef(point))


def anchor_to_geodetic(point_in_anchor, anchor: CellId) -> Geodetic:
    return to_geodetic(anchor_frame(anchor).apply(point_in_anchor))


@dataclass(frozen=True)
class RunFrame:
    """The one frame a run computes in (04a §2.3)."""

    anchor: CellId
    origin_wgs84: Geodetic
    datum: Datum = DEFAULT_DATUM


def make_run_frame(cell: CellId, datum: Datum = DEFAULT_DATUM) -> RunFrame:
    """The run frame of the anchor cell containing ``cell`` (any level at or below the anchor level)."""
    if cell.level < ANCHOR_LEVEL:
        raise ValueError(f"{cell} is coarser than an anchor cell")
    anchor = cell.ancestor(ANCHOR_LEVEL)
    return RunFrame(anchor, cell_centre_geodetic(anchor), datum)


def distance_from_run_anchor(point_in_run) -> float:
    """The horizontal distance from the run frame's origin, for the 10 km warning (04a §2.3)."""
    point = np.asarray(point_in_run, dtype=np.float64)
    return math.hypot(float(point[0]), float(point[1]))


# =====================================================================================================
# Yaw and heading (04a §2.1 rule 4)
# =====================================================================================================


def yaw_to_heading_deg(yaw_rad: float) -> float:
    """Yaw (counter-clockwise from east, radians) → compass heading (clockwise from north) in [0, 360)."""
    heading = (90.0 - math.degrees(yaw_rad)) % 360.0
    return 0.0 if heading == 360.0 else heading


def heading_deg_to_yaw(heading_deg: float) -> float:
    """Compass heading → yaw in (-π, π]."""
    yaw = math.radians(90.0 - heading_deg)
    yaw = math.remainder(yaw, 2.0 * math.pi)
    return math.pi if yaw == -math.pi else yaw


# =====================================================================================================
# Epoch shift: the ITRF2020 plate-motion model (04a §2.1)
# =====================================================================================================

MILLIARCSECOND_RAD = math.pi / (180.0 * 3600.0 * 1000.0)

# Euler pole rotation rates (ωx, ωy, ωz) in milliarcseconds per year, ITRF2020-PMM
# (Altamimi et al., 2023, "ITRF2020 plate motion model", Geophysical Research Letters). Adding a plate
# is a data change. The model's origin rate bias is left out: it moves every point by the same
# sub-millimetre-per-year offset, which cancels within a world.
PLATE_ROTATION_RATES_MAS_PER_YEAR = {
    "eurasia": (-0.085, -0.519, 0.753),
}


def plate_velocity_ecef(point_ecef, plate: str = "eurasia") -> np.ndarray:
    """The plate's velocity at an ECEF point, metres per year: ω × X."""
    try:
        rates = PLATE_ROTATION_RATES_MAS_PER_YEAR[plate]
    except KeyError:
        raise ValueError(f"no plate-motion model for plate {plate!r}") from None
    omega = np.array(rates, dtype=np.float64) * MILLIARCSECOND_RAD
    return np.cross(omega, np.asarray(point_ecef, dtype=np.float64))


def shift_epoch(point: Geodetic, from_epoch: float, to_epoch: float, plate: str = "eurasia") -> Geodetic:
    """Moves a point fixed to a plate from one epoch (decimal year) to another, linearly."""
    ecef = to_ecef(point)
    return to_geodetic(ecef + plate_velocity_ecef(ecef, plate) * (to_epoch - from_epoch))
