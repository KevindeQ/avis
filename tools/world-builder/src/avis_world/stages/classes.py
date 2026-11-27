"""Classes on faces (04b §8.2)."""

from __future__ import annotations

import numpy as np

from avis_world.class_table import load_class_table
from avis_world.semantics import SemanticsSettings, classify_tile
from avis_world.stages.base import BuildContext, Mode, Stage
from avis_world.tiling import move_points

NEAR_TILE_M = 1.0  # labelled points this close to a tile can vote on its faces


def _by_anchor(context: BuildContext, points: np.ndarray):
    """Yields (tile, mesh, points of the tile's anchor frame near the tile as a mask, local points) per tile."""
    surface = context.results["surface"]
    working = context.results["trajectory"].anchor
    cache: dict = {}
    for tile, mesh in sorted(surface.tiles.items()):
        if mesh.anchor not in cache:
            cache[mesh.anchor] = move_points(points, working, mesh.anchor)
        local = cache[mesh.anchor]
        low = mesh.frame.corners.min(axis=0) - NEAR_TILE_M
        high = mesh.frame.corners.max(axis=0) + NEAR_TILE_M
        box = np.flatnonzero(np.all((local[:, :2] >= low[:2]) & (local[:, :2] <= high[:2]), axis=1))
        yield tile, mesh, box[mesh.frame.near(local[box], NEAR_TILE_M)], local


def _trajectory_in(context: BuildContext, anchor) -> np.ndarray:
    trajectory = context.results["trajectory"]
    return move_points(trajectory.positions, trajectory.anchor, anchor)


def _classify_job(mesh, points, classes, weights, trajectory, table, settings) -> tuple[np.ndarray, dict]:
    """One tile's classes (a job of the build's ``TilePool``): the classes and the statistics."""
    statistics = classify_tile(mesh, points, classes, weights, trajectory, table, settings)
    return mesh.classes, statistics


def _classify(context: BuildContext, jobs: list[tuple]) -> list[dict]:
    per_tile = []
    for job, (classes, statistics) in zip(jobs, context.pool.map(_classify_job, jobs)):
        job[0].classes = classes
        per_tile.append(statistics)
    return per_tile


def _summarise(per_tile: list[dict]) -> dict:
    keys = sorted({key for statistics in per_tile for key in statistics})
    return {key: int(sum(statistics.get(key, 0) for statistics in per_tile)) for key in keys}


class SemanticsProvided(Stage):
    """A weighted majority vote of the provided labelled points per face, then the geometric fallback."""

    stage = "semantics"
    mode = Mode.provided
    method = "a vote of the provided labels per face"

    def run(self, context: BuildContext) -> None:
        from avis_world.stages.surface import static_points

        table = load_class_table()
        settings = SemanticsSettings()
        points, _, weights, classes = static_points(context)
        jobs = [(mesh, local[near], classes[near], weights[near], _trajectory_in(context, mesh.anchor), table, settings)
                for _, mesh, near, local in _by_anchor(context, points)]
        per_tile = _classify(context, jobs)
        context.results.setdefault("capabilities", set()).add("semantics")
        context.settings[self.stage] = {"method": "vote of the provided labels", **settings.as_dict(),
                                        "statistics": _summarise(per_tile)}


class SemanticsFromGeometry(Stage):
    """Without labels or a segmenter: ground if flat, low and near the trajectory, else obstacle (04b §2.5)."""

    stage = "semantics"
    mode = Mode.compute
    method = "ground or obstacle from geometry"

    def run(self, context: BuildContext) -> None:
        table = load_class_table()
        settings = SemanticsSettings()
        per_tile = _classify(context, [(mesh, None, None, None, _trajectory_in(context, mesh.anchor), table, settings)
                                       for _, mesh in sorted(context.results["surface"].tiles.items())])
        context.settings[self.stage] = {"method": "geometry only", **settings.as_dict(), "statistics": _summarise(per_tile)}
