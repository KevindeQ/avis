"""Reflectivity on faces (04b §8.3, D-255).

Recorded intensity is modelled as ``gain(ring) × ρ × cos θ / r^p``. Each kept return is assigned to the
nearest face centroid within ``radius_voxels`` of its tile's voxel, and corrected to
``ρ = I × r^p / (gain(ring) × max(cos θ, min_cos))``, clipped to [0, 1], with θ between the ray and that
face's normal. A face's ρ is the median of its corrected returns once it has ``min_returns``, otherwise
its class's default reflectivity.

The rig gives the model per lidar in its properties: ``range_exponent`` (``p``; when left out, 0 if the
``intensity_model`` says reflectance or isn't given, which is what KITTI-360's rig says) and optional
``ring_gains`` (one per ring, default 1).
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from avis_world.class_table import ClassTable
from avis_world.mesh import TileMesh, face_normals


@dataclass(frozen=True)
class IntensityModel:
    range_exponent: float = 0.0
    ring_gains: tuple[float, ...] = ()

    @staticmethod
    def from_properties(properties: dict) -> IntensityModel:
        exponent = properties.get("range_exponent")
        if exponent is None:
            model = str(properties.get("intensity_model", "reflectance")).lower()
            exponent = 0.0 if "reflectance" in model else 2.0
        gains = tuple(float(value) for value in properties.get("ring_gains") or ())
        return IntensityModel(float(exponent), gains)

    def gain(self, ring: np.ndarray | None, count: int) -> np.ndarray:
        if not self.ring_gains or ring is None:
            return np.ones(count)
        gains = np.asarray(self.ring_gains, dtype=np.float64)
        return gains[np.clip(np.asarray(ring, dtype=np.int64), 0, len(gains) - 1)]

    def as_dict(self) -> dict:
        return {"range_exponent": self.range_exponent, "ring_gains": list(self.ring_gains)}


@dataclass(frozen=True)
class ReflectivitySettings:
    min_returns: int = 5  # 04b §8.3
    radius_voxels: float = 1.5  # a return is a face's when it's this close to the face's centroid
    min_cos: float = 0.1

    def as_dict(self) -> dict:
        return {"min_returns": self.min_returns, "radius_voxels": self.radius_voxels, "min_cos": self.min_cos,
                "statistic": "median of the corrected returns"}


@dataclass
class Returns:
    """Kept returns in one anchor frame: where they hit, where the sensor was, and the recorded value."""

    points: np.ndarray  # n × 3
    origins: np.ndarray  # n × 3
    intensity: np.ndarray  # n
    gain: np.ndarray  # n, gain(ring)
    range_exponent: np.ndarray  # n


def to_byte(rho: np.ndarray) -> np.ndarray:
    return np.round(np.clip(rho, 0.0, 1.0) * 255.0).astype(np.uint8)


def class_defaults(classes: np.ndarray, table: ClassTable) -> np.ndarray:
    lookup = np.zeros(256)
    for info in table.classes:
        lookup[info.id] = info.default_reflectivity
    return lookup[classes.astype(np.int64)]


def face_reflectivity(mesh: TileMesh, returns: Returns | None, table: ClassTable,
                      settings: ReflectivitySettings = ReflectivitySettings()) -> dict:
    """Sets ``mesh.reflectivity`` (needs ``mesh.classes``); ``returns`` None gives every face its class default."""
    from scipy.spatial import cKDTree

    rho = class_defaults(mesh.classes, table)
    measured = 0
    face = np.zeros(0, dtype=np.int64)
    if returns is not None and len(returns.points) and len(mesh.triangles):
        centroids = mesh.positions[mesh.triangles].mean(axis=1)
        distance, face = cKDTree(centroids).query(returns.points, distance_upper_bound=settings.radius_voxels * mesh.voxel)
        hit = np.isfinite(distance)
        face = face[hit]
    if len(face):  # some return is near a face
        normals = face_normals(mesh.positions, mesh.triangles)
        normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-300)
        ray = returns.points[hit] - returns.origins[hit]
        ranges = np.maximum(np.linalg.norm(ray, axis=1), 1e-9)
        cos = np.abs(np.sum(normals[face] * ray, axis=1)) / ranges
        corrected = np.clip(returns.intensity[hit] * ranges ** returns.range_exponent[hit]
                            / (returns.gain[hit] * np.maximum(cos, settings.min_cos)), 0.0, 1.0)
        order = np.lexsort((corrected, face))
        face, corrected = face[order], corrected[order]
        starts = np.flatnonzero(np.r_[True, face[1:] != face[:-1]])
        counts = np.diff(np.r_[starts, len(face)])
        enough = counts >= settings.min_returns
        low = starts + (counts - 1) // 2
        high = starts + counts // 2
        medians = 0.5 * (corrected[low] + corrected[high])
        rho[face[starts[enough]]] = medians[enough]
        measured = int(np.count_nonzero(enough))
    mesh.reflectivity = to_byte(rho)
    return {"measured_faces": measured, "default_faces": int(len(mesh.triangles) - measured)}
