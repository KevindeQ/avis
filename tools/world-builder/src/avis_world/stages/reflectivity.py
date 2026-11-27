"""Reflectivity (04b §8.3, D-255)."""

from __future__ import annotations

import numpy as np

from avis_world.class_table import load_class_table
from avis_world.reflectivity import IntensityModel, ReflectivitySettings, Returns, face_reflectivity
from avis_world.stages.base import BuildContext, Mode, Stage
from avis_world.stages.classes import _by_anchor, _summarise


def _reflectivity_job(mesh, returns, table, settings) -> tuple[np.ndarray, dict]:
    """One tile's reflectivity (a job of the build's ``TilePool``)."""
    statistics = face_reflectivity(mesh, returns, table, settings)
    return mesh.reflectivity, statistics


def _reflect(context: BuildContext, jobs: list[tuple]) -> list[dict]:
    per_tile = []
    for job, (reflectivity, statistics) in zip(jobs, context.pool.map(_reflectivity_job, jobs)):
        job[0].reflectivity = reflectivity
        per_tile.append(statistics)
    return per_tile


class ReflectivityFromReturns(Stage):
    """Each face's median of its corrected lidar returns, or its class's default under 5 returns."""

    stage = "reflectivity"
    mode = Mode.compute
    method = "the median of each face's corrected lidar returns"

    def run(self, context: BuildContext) -> None:
        table = load_class_table()
        settings = ReflectivitySettings()
        removal = context.results["dynamic_removal"]
        models = {sensor_id: IntensityModel.from_properties(context.recording.sensors[sensor_id].properties)
                  for sensor_id in sorted({sweep.sensor for sweep in removal.sweeps})}
        parts = []
        for sweep in removal.sweeps:
            if sweep.intensity is None:
                continue
            kept = sweep.removed == 0
            model = models[sweep.sensor]
            count = int(np.count_nonzero(kept))
            parts.append((sweep.points[kept], np.broadcast_to(sweep.origin, (count, 3)),
                          np.asarray(sweep.intensity, dtype=np.float64)[kept],
                          model.gain(None if sweep.ring is None else sweep.ring[kept], count),
                          np.full(count, model.range_exponent)))
        if not parts:
            context.warn(self.stage, "no sweep has intensity: every face takes its class's default")
        points = np.vstack([p[0] for p in parts]) if parts else np.zeros((0, 3))
        origins = np.vstack([p[1] for p in parts]) if parts else np.zeros((0, 3))
        intensity, gain, exponent = (np.concatenate([p[i] for p in parts]) if parts else np.zeros(0) for i in (2, 3, 4))
        jobs = []
        for _, mesh, near, local in _by_anchor(context, np.vstack([points, origins])):
            count = len(points)
            selected = near[near < count]
            returns = Returns(local[selected], local[count + selected], intensity[selected], gain[selected], exponent[selected])
            jobs.append((mesh, returns, table, settings))
        per_tile = _reflect(context, jobs)
        if parts:
            context.results.setdefault("capabilities", set()).add("reflectivity")
        context.settings[self.stage] = {**settings.as_dict(), "models": {k: m.as_dict() for k, m in models.items()},
                                        "statistics": _summarise(per_tile)}


class ReflectivityClassDefaults(Stage):
    """Without lidar intensity: every face takes its class's default reflectivity."""

    stage = "reflectivity"
    mode = Mode.compute
    method = "every face's class default"

    def run(self, context: BuildContext) -> None:
        table = load_class_table()
        per_tile = _reflect(context, [(mesh, None, table, ReflectivitySettings())
                                      for _, mesh in sorted(context.results["surface"].tiles.items())])
        context.settings[self.stage] = {"method": "class defaults", "statistics": _summarise(per_tile)}
