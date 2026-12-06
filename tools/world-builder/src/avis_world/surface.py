"""Surface reconstruction per leaf tile (04b §6, §7; D-251, D-252, D-253).

``build_surface`` takes the static points (working frame) with oriented normals and weights, the kept
returns of each sweep, and the trajectory, and returns one ``TileMesh`` per leaf tile that owns points:

1. The tile's **voxel size** by the horizontal distance from its footprint to the nearest trajectory
   position (04b §6.2: near, middle, far).
2. **TSDF fusion and marching cubes** (``avis_world.tsdf``) over the points within ``overlap_m`` of the
   tile, in the tile's anchor frame.
3. Faces **seen in fewer than ``min_sweeps`` sweeps** are dropped (a sweep sees a face when it has a
   kept return within about one truncation distance of it), and so are **pieces of the mesh smaller than
   ``min_piece_m2``**, its faces joined through shared vertices: specks a few centimetres across that float
   over the road (task 21.6).
4. **Holes in the road** are filled and flagged (``mesh.fill_road_holes``), before cutting, so a hole
   across a border is filled the same way by both tiles when it lies within both overlaps.
5. The mesh is **cut along the tile's border planes**.
6. Once every tile is built, **neighbours are zipped** along their shared edges.

Steps 1 to 5 are one job per tile, run on the build's ``TilePool`` (04b §10); the zip runs here, in tile order.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np

from avis_world.geo import CellId
from avis_world.mesh import (
    FILLED, HoleSettings, SeenCells, TileMesh, compact, cut_to_tile, faces_seen, fill_road_holes, seen_counts,
    small_components, zip_border,
)
from avis_world.parallel import SERIAL, TilePool
from avis_world.tiling import SIDES, TileFrame, edge_neighbour, move_directions, move_points, owned_tiles, tile_frame
from avis_world.tsdf import TsdfSettings, extract_mesh, integrate

BANDS = (("near", 15.0), ("middle", 40.0), ("far", math.inf))  # 04b §6.2: band, up to this distance
DEFAULT_VOXEL = {"near": 0.05, "middle": 0.08, "far": 0.16}


@dataclass(frozen=True)
class SurfaceSettings:
    voxel: dict = field(default_factory=lambda: dict(DEFAULT_VOXEL))
    overlap_m: float = 5.0  # points within this of a tile are reconstructed with it (a parked car's length)
    min_sweeps: int = 2  # a face is kept only if seen in at least this many sweeps
    min_piece_m2: float = 0.1  # a piece of the mesh smaller than this is dropped (specks over the road, task 21.6)
    min_points: int = 10  # a tile owning fewer static points isn't built
    min_range_m: float = 1.0  # the 1/r² weight's range is at least this
    min_cos: float = 0.05  # the cos θ weight is at least this
    zip_tolerance_voxels: float = 2.0  # a neighbour's border vertex this close to a border edge is inserted into it
    tsdf: TsdfSettings = TsdfSettings()
    holes: HoleSettings = HoleSettings()

    def band(self, distance: float) -> tuple[str, float]:
        for name, limit in BANDS:
            if distance <= limit:
                return name, float(self.voxel[name])
        raise AssertionError("unreachable")

    def as_dict(self) -> dict:
        return {
            "method": "tsdf", "voxel_m": dict(self.voxel), "bands_m": {"near": 15.0, "middle": 40.0},
            **self.tsdf.as_dict(), "weights": "1/r^2 * cos(theta), r and theta from the nearest sensor position",
            "min_range_m": self.min_range_m, "min_cos": self.min_cos, "min_sweeps": self.min_sweeps,
            "min_piece_m2": self.min_piece_m2,
            "overlap_m": self.overlap_m, "min_points": self.min_points,
            "zip_tolerance_voxels": self.zip_tolerance_voxels, "road_holes": self.holes.as_dict(),
        }


@dataclass
class Surface:
    tiles: dict[CellId, TileMesh]
    settings: SurfaceSettings
    statistics: dict = field(default_factory=dict)


def oriented_weights(points: np.ndarray, normals: np.ndarray, origins: np.ndarray,
                     settings: SurfaceSettings = SurfaceSettings()) -> tuple[np.ndarray, np.ndarray]:
    """Normals turned towards the nearest sensor position, and the TSDF weights ``cos θ / r²`` (04b §6.2)."""
    from scipy.spatial import cKDTree

    points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
    normals = np.asarray(normals, dtype=np.float64).reshape(-1, 3)
    if len(points) == 0:
        return normals, np.zeros(0)
    _, nearest = cKDTree(np.asarray(origins, dtype=np.float64).reshape(-1, 3)).query(points)
    to_sensor = origins[nearest] - points
    distance = np.maximum(np.linalg.norm(to_sensor, axis=1), 1e-12)
    facing = np.sum(normals * to_sensor, axis=1) / distance
    oriented = np.where((facing < 0.0)[:, None], -normals, normals)
    weights = np.maximum(np.abs(facing), settings.min_cos) / np.maximum(distance, settings.min_range_m) ** 2
    return oriented, weights


def reconstruct_tile(frame: TileFrame, points: np.ndarray, normals: np.ndarray, weights: np.ndarray, voxel: float,
                     band: str, seen: SeenCells | None, settings: SurfaceSettings = SurfaceSettings()) -> TileMesh:
    """Steps 2–5 for one tile; the points are in the tile's anchor frame, already within its overlap."""
    statistics = {"points": int(len(points))}
    tsdf = integrate(points, normals, weights, voxel, settings.tsdf)
    positions, triangles = extract_mesh(tsdf, settings.tsdf)
    statistics["voxels"] = int(len(tsdf.keys))
    statistics["triangles_extracted"] = int(len(triangles))
    if seen is not None and len(triangles):
        keep = faces_seen(positions, triangles, seen) >= settings.min_sweeps
        statistics["unseen_dropped"] = int(np.count_nonzero(~keep))
        triangles = triangles[keep]
    if len(triangles):
        small = small_components(positions, triangles, settings.min_piece_m2)
        statistics["small_pieces_dropped"] = int(np.count_nonzero(small))
        triangles = triangles[~small]
    if len(triangles):
        positions, triangles = compact(positions, triangles)
    flags = np.zeros(len(triangles), dtype=np.uint8)
    triangles, flags, holes = fill_road_holes(positions, triangles, flags, settings.holes)
    statistics["road_holes"] = holes.as_dict()
    positions, triangles, flags = cut_to_tile(positions, triangles, flags, frame)
    statistics["triangles"] = int(len(triangles))
    statistics["filled_triangles"] = int(np.count_nonzero(flags & FILLED))
    return TileMesh(frame, voxel, band, positions, triangles, flags, statistics)


def zip_tiles(tiles: dict[CellId, TileMesh], settings: SurfaceSettings = SurfaceSettings()) -> dict:
    """Zips every pair of built neighbours along their shared edge, in tile order (east, then south)."""
    inserted = unmatched = 0
    for tile in sorted(tiles):
        for side in ("east", "south"):
            neighbour = edge_neighbour(tile, side)
            if neighbour is None or neighbour not in tiles:
                continue
            first, second = tiles[tile], tiles[neighbour]
            tolerance = settings.zip_tolerance_voxels * max(first.voxel, second.voxel)
            other = {"east": "west", "south": "north"}[side]
            report = zip_border(first, SIDES.index(side), second, SIDES.index(other), tolerance)
            inserted += report.inserted
            unmatched += report.unmatched
            for mesh in (first, second):
                mesh.statistics["zip_unmatched"] = mesh.statistics.get("zip_unmatched", 0) + report.unmatched
    return {"inserted": inserted, "unmatched": unmatched}


def _reconstruct_job(tile: CellId, points: np.ndarray, normals: np.ndarray, weights: np.ndarray, voxel: float,
                     band: str, seen: SeenCells | None, settings: SurfaceSettings) -> TileMesh:
    return reconstruct_tile(tile_frame(tile), points, normals, weights, voxel, band, seen, settings)


def seen_margin(voxel: float, settings: SurfaceSettings) -> float:
    """How far beyond its points a tile's extracted mesh can reach: the TSDF's truncation and lateral reach,
    plus a voxel for the vertices between voxels and one for rounding."""
    return (settings.tsdf.truncation_voxels + settings.tsdf.lateral_voxels + 2.0) * voxel


def build_surface(points: np.ndarray, normals: np.ndarray, weights: np.ndarray, sweeps: list[np.ndarray],
                  trajectory: np.ndarray, working: CellId, settings: SurfaceSettings = SurfaceSettings(),
                  pool: TilePool = SERIAL) -> Surface:
    """Every tile's mesh (see the module's steps); all inputs are in the working anchor frame ``working``.

    ``sweeps`` is the kept returns of each sweep (an empty list skips the sweep-count rule);
    ``trajectory`` the recorded positions the voxel bands are measured from. Each tile gets its points and
    the seen cells around them (``SeenCells.within``), so a job carries only its own tile's data.
    """
    points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
    owned = {tile: indices for tile, indices in owned_tiles(points, working).items() if len(indices) >= settings.min_points}
    by_anchor: dict[CellId, list[CellId]] = {}
    for tile in owned:
        by_anchor.setdefault(tile.ancestor(16), []).append(tile)

    jobs, extra = [], []
    for anchor in sorted(by_anchor):
        local_points = move_points(points, working, anchor)
        local_normals = move_directions(np.asarray(normals, dtype=np.float64), working, anchor)
        local_trajectory = move_points(np.asarray(trajectory, dtype=np.float64).reshape(-1, 3), working, anchor)
        local_sweeps = [move_points(sweep, working, anchor) for sweep in sweeps]
        seen_by_voxel: dict[float, SeenCells] = {}
        for tile in sorted(by_anchor[anchor]):
            frame = tile_frame(tile)
            distance = float(frame.distance_xy(local_trajectory).min()) if len(local_trajectory) else math.inf
            band, voxel = settings.band(distance)
            low = frame.corners.min(axis=0) - settings.overlap_m
            high = frame.corners.max(axis=0) + settings.overlap_m
            box = np.flatnonzero(np.all((local_points[:, :2] >= low[:2]) & (local_points[:, :2] <= high[:2]), axis=1))
            selected = box[frame.near(local_points[box], settings.overlap_m)]
            seen = None
            if sweeps:
                if voxel not in seen_by_voxel:
                    seen_by_voxel[voxel] = seen_counts(local_sweeps, settings.tsdf.truncation_voxels * voxel)
                seen = seen_by_voxel[voxel]
                if len(selected):
                    margin = seen_margin(voxel, settings)
                    seen = seen.within(local_points[selected].min(axis=0) - margin,
                                       local_points[selected].max(axis=0) + margin)
            jobs.append((tile, local_points[selected], local_normals[selected], weights[selected], voxel, band, seen,
                         settings))
            extra.append({"owned_points": int(len(owned[tile])),
                          "trajectory_distance_m": round(distance, 3) if math.isfinite(distance) else None})

    tiles: dict[CellId, TileMesh] = {}
    for job, mesh, statistics in zip(jobs, pool.map(_reconstruct_job, jobs), extra):
        mesh.statistics.update(statistics)
        if len(mesh.triangles):
            tiles[job[0]] = mesh

    zipped = zip_tiles(tiles, settings)
    statistics = {
        "tiles": len(tiles),
        "tiles_per_band": {name: sum(1 for mesh in tiles.values() if mesh.band == name) for name, _ in BANDS},
        "triangles": int(sum(len(mesh.triangles) for mesh in tiles.values())),
        "filled_triangles": int(sum(np.count_nonzero(mesh.flags & FILLED) for mesh in tiles.values())),
        "small_pieces_dropped": int(sum(mesh.statistics.get("small_pieces_dropped", 0) for mesh in tiles.values())),
        "road_holes": {key: sum(mesh.statistics["road_holes"][key] for mesh in tiles.values())
                       for key in ("filled", "too_large", "not_ground", "failed")},
        "zip": zipped,
    }
    return Surface(tiles, settings, statistics)
