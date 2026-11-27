"""Surface reconstruction (04b §6). Milestone 1 fuses the provided static points; from raw sweeps is milestone 3's."""

from __future__ import annotations

import numpy as np

from avis_world.stages.base import BuildContext, Mode, Stage
from avis_world.surface import SurfaceSettings, build_surface, oriented_weights


class TsdfFromFusedPoints(Stage):
    """TSDF fusion per tile, then marching cubes (D-252), on the provided fused points that removal kept.

    The sweeps' kept returns decide which faces were seen in enough sweeps; their sensor positions give
    each fused point its weight and turn its normal towards the sensor. ``parameters``: ``voxel``
    (near, middle, far). The result ``surface`` is a ``Surface``: one ``TileMesh`` per leaf tile.
    """

    stage = "surface"
    mode = Mode.provided
    method = "TSDF per tile from the provided fused points"

    def run(self, context: BuildContext) -> None:
        removal = context.results["dynamic_removal"]
        trajectory = context.results["trajectory"]
        settings = SurfaceSettings(voxel=dict(self.parameters.get("voxel") or SurfaceSettings().voxel))
        if removal.fused is None:
            raise RuntimeError("the surface needs the provided fused points, and the recording has none")
        kept = removal.fused_removed == 0
        points = removal.fused.positions[kept]
        sweeps = [sweep.points[sweep.removed == 0] for sweep in removal.sweeps]
        origins = (np.array([sweep.origin for sweep in removal.sweeps]) if removal.sweeps
                   else trajectory.positions)
        if not removal.sweeps:
            context.warn(self.stage, "no sweeps: weights are measured from the vehicle's positions and the "
                                     f"rule that faces are seen in {settings.min_sweeps} sweeps isn't applied")
        normals, weights = oriented_weights(points, removal.fused.normals[kept], origins, settings)
        surface = build_surface(points, normals, weights, sweeps, trajectory.positions, trajectory.anchor, settings)
        context.results[self.stage] = surface

        statistics = dict(surface.statistics)
        if statistics["road_holes"]["too_large"]:
            context.warn(self.stage, f"{statistics['road_holes']['too_large']} holes in the ground are larger than "
                                     f"{settings.holes.max_area_m2} m2 and stay open")
        if statistics["zip"]["unmatched"]:
            context.warn(self.stage, f"{statistics['zip']['unmatched']} border vertices found no edge of the "
                                     "neighbouring tile to zip into (left for welding at load)")
        if not surface.tiles:
            context.warn(self.stage, "no tile has a surface")
        context.settings[self.stage] = {**settings.as_dict(), "statistics": statistics}
