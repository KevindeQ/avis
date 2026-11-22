"""
The little geodesy the adapters need at ingest: WGS84 geodetic ↔ ECEF, local ENU frames, KITTI-360's Mercator frame and
rotation helpers. It follows avis_world.geo (tools/world-builder) and avis::geo (C++), whose golden vectors
(tests/data/geo/golden_vectors.json) this module is tested against; data-trace doesn't depend on the world builder.
"""

from dataclasses import dataclass
import calendar
from datetime import datetime, timezone

import numpy as np

WGS84_SEMI_MAJOR_AXIS = 6378137.0
WGS84_FLATTENING = 1.0 / 298.257223563
WGS84_ECCENTRICITY_SQUARED = WGS84_FLATTENING * (2.0 - WGS84_FLATTENING)


def to_ecef(latitude_deg, longitude_deg, height_m) -> np.ndarray:
    """
    Geodetic (degrees, ellipsoidal metres) → ECEF metres; broadcasts over arrays, returns (..., 3)
    """
    latitude = np.radians(latitude_deg)
    longitude = np.radians(longitude_deg)
    sin_latitude = np.sin(latitude)
    radius = WGS84_SEMI_MAJOR_AXIS / np.sqrt(1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude * sin_latitude)
    horizontal = (radius + height_m) * np.cos(latitude)
    return np.stack([
        horizontal * np.cos(longitude),
        horizontal * np.sin(longitude),
        (radius * (1.0 - WGS84_ECCENTRICITY_SQUARED) + height_m) * sin_latitude,
    ], axis=-1)


def to_geodetic(ecef) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """
    ECEF → (latitude°, longitude°, ellipsoidal height m), the same fixed-point iteration as avis_world.geo
    """
    ecef = np.asarray(ecef, dtype=np.float64)
    x, y, z = ecef[..., 0], ecef[..., 1], ecef[..., 2]
    horizontal = np.hypot(x, y)
    latitude = np.arctan2(z, horizontal * (1.0 - WGS84_ECCENTRICITY_SQUARED))
    for _ in range(10):
        sin_latitude = np.sin(latitude)
        radius = WGS84_SEMI_MAJOR_AXIS / np.sqrt(1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude * sin_latitude)
        latitude = np.arctan2(z + WGS84_ECCENTRICITY_SQUARED * radius * sin_latitude, horizontal)
    sin_latitude, cos_latitude = np.sin(latitude), np.cos(latitude)
    radius = WGS84_SEMI_MAJOR_AXIS / np.sqrt(1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude * sin_latitude)
    height = horizontal * cos_latitude + z * sin_latitude - radius * (1.0 - WGS84_ECCENTRICITY_SQUARED * sin_latitude * sin_latitude)
    return np.degrees(latitude), np.degrees(np.arctan2(y, x)), height


def enu_basis(latitude_deg, longitude_deg) -> np.ndarray:
    """
    The ENU axes in ECEF as the columns of a 3 × 3 matrix (ENU → ECEF rotation); broadcasts, returns (..., 3, 3)
    """
    latitude = np.radians(latitude_deg)
    longitude = np.radians(longitude_deg)
    sin_latitude, cos_latitude = np.sin(latitude), np.cos(latitude)
    sin_longitude, cos_longitude = np.sin(longitude), np.cos(longitude)
    zero = np.zeros_like(sin_latitude)
    east = np.stack([-sin_longitude, cos_longitude, zero], axis=-1)
    north = np.stack([-sin_latitude * cos_longitude, -sin_latitude * sin_longitude, cos_latitude], axis=-1)
    up = np.stack([cos_latitude * cos_longitude, cos_latitude * sin_longitude, sin_latitude], axis=-1)
    return np.stack([east, north, up], axis=-1)


@dataclass(frozen=True)
class LocalEnuFrame:
    """
    A local ENU frame at a geodetic origin (on or off the ellipsoid): the geo frame kind "local_enu" of a sequence pack
    """
    latitude_deg: float
    longitude_deg: float
    height_m: float

    @property
    def origin_ecef(self) -> np.ndarray:
        return to_ecef(self.latitude_deg, self.longitude_deg, self.height_m)

    @property
    def rotation(self) -> np.ndarray:
        """
        ENU → ECEF
        """
        return enu_basis(self.latitude_deg, self.longitude_deg)

    def from_geodetic(self, latitude_deg, longitude_deg, height_m) -> np.ndarray:
        return (to_ecef(latitude_deg, longitude_deg, height_m) - self.origin_ecef) @ self.rotation

    def to_geodetic(self, points) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        return to_geodetic(np.asarray(points) @ self.rotation.T + self.origin_ecef)

    def rotation_from_local_enu(self, latitude_deg, longitude_deg) -> np.ndarray:
        """
        The rotation from the ENU frame at a point into this frame: (..., 3, 3)
        """
        return self.rotation.T @ enu_basis(latitude_deg, longitude_deg)

    def as_geo_frame(self) -> dict:
        return {"kind": "local_enu", "origin": {
            "latitude_deg": float(self.latitude_deg), "longitude_deg": float(self.longitude_deg), "height_m": float(self.height_m)}}


@dataclass(frozen=True)
class MercatorFrame:
    """
    KITTI-360's pose frame: a spherical Mercator projection (earth radius 6378137 m) scaled by cos(scale latitude),
    with its origin at a fixed point and heights as given; x east, y north, z up. Used only inside the adapter.
    """
    scale_latitude_deg: float
    origin_latitude_deg: float
    origin_longitude_deg: float

    @property
    def scale(self) -> float:
        return float(np.cos(np.radians(self.scale_latitude_deg)))

    def _project(self, latitude_deg, longitude_deg) -> tuple[np.ndarray, np.ndarray]:
        x = self.scale * np.radians(longitude_deg) * WGS84_SEMI_MAJOR_AXIS
        y = self.scale * WGS84_SEMI_MAJOR_AXIS * np.log(np.tan(np.radians(90.0 + np.asarray(latitude_deg)) / 2.0))
        return x, y

    def from_latitude_longitude(self, latitude_deg, longitude_deg) -> tuple[np.ndarray, np.ndarray]:
        x, y = self._project(latitude_deg, longitude_deg)
        origin_x, origin_y = self._project(self.origin_latitude_deg, self.origin_longitude_deg)
        return x - origin_x, y - origin_y

    def to_latitude_longitude(self, x, y) -> tuple[np.ndarray, np.ndarray]:
        origin_x, origin_y = self._project(self.origin_latitude_deg, self.origin_longitude_deg)
        x = np.asarray(x, dtype=np.float64) + origin_x
        y = np.asarray(y, dtype=np.float64) + origin_y
        longitude = np.degrees(x / (self.scale * WGS84_SEMI_MAJOR_AXIS))
        latitude = 360.0 / np.pi * np.arctan(np.exp(y / (self.scale * WGS84_SEMI_MAJOR_AXIS))) - 90.0
        return latitude, longitude

    def as_geo_frame(self) -> dict:
        return {"kind": "kitti360_mercator", "scale_latitude_deg": self.scale_latitude_deg,
                "origin": {"latitude_deg": self.origin_latitude_deg, "longitude_deg": self.origin_longitude_deg}}


def matrix_to_quaternion(rotation) -> tuple[float, float, float, float]:
    """
    A rotation matrix → unit quaternion (w, x, y, z) with w ≥ 0 (Shepperd's method)
    """
    m = np.asarray(rotation, dtype=np.float64)
    trace = m[0, 0] + m[1, 1] + m[2, 2]
    if trace > 0:
        s = 2.0 * np.sqrt(1.0 + trace)
        q = np.array([0.25 * s, (m[2, 1] - m[1, 2]) / s, (m[0, 2] - m[2, 0]) / s, (m[1, 0] - m[0, 1]) / s])
    elif m[0, 0] > m[1, 1] and m[0, 0] > m[2, 2]:
        s = 2.0 * np.sqrt(1.0 + m[0, 0] - m[1, 1] - m[2, 2])
        q = np.array([(m[2, 1] - m[1, 2]) / s, 0.25 * s, (m[0, 1] + m[1, 0]) / s, (m[0, 2] + m[2, 0]) / s])
    elif m[1, 1] > m[2, 2]:
        s = 2.0 * np.sqrt(1.0 + m[1, 1] - m[0, 0] - m[2, 2])
        q = np.array([(m[0, 2] - m[2, 0]) / s, (m[0, 1] + m[1, 0]) / s, 0.25 * s, (m[1, 2] + m[2, 1]) / s])
    else:
        s = 2.0 * np.sqrt(1.0 + m[2, 2] - m[0, 0] - m[1, 1])
        q = np.array([(m[1, 0] - m[0, 1]) / s, (m[0, 2] + m[2, 0]) / s, (m[1, 2] + m[2, 1]) / s, 0.25 * s])
    q /= np.linalg.norm(q)
    if q[0] < 0:
        q = -q
    return tuple(float(value) for value in q)


def nearest_rotation(matrix) -> np.ndarray:
    """
    The rotation closest to a 3 × 3 matrix (polar decomposition), for calibrations rounded to a few digits
    """
    u, _, vt = np.linalg.svd(np.asarray(matrix, dtype=np.float64))
    rotation = u @ vt
    if np.linalg.det(rotation) < 0:
        u[:, -1] = -u[:, -1]
        rotation = u @ vt
    return rotation


def decimal_year(timestamp_ns: int) -> float:
    """
    The epoch of a UTC timestamp as a decimal year (2013-05-28 → 2013.40)
    """
    moment = datetime.fromtimestamp(timestamp_ns // 1_000_000_000, tz=timezone.utc)
    start = calendar.timegm((moment.year, 1, 1, 0, 0, 0))
    end = calendar.timegm((moment.year + 1, 1, 1, 0, 0, 0))
    return moment.year + (timestamp_ns / 1e9 - start) / (end - start)
