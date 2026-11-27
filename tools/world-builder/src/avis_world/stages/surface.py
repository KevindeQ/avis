"""Surface reconstruction (04b §6). Milestone 1 fuses the provided static points; from raw sweeps is milestone 3's."""

from __future__ import annotations

from avis_world.stages.base import Mode, PendingStage


class TsdfFromFusedPoints(PendingStage):
    """TSDF fusion per tile, then marching cubes (D-252), on the provided fused static points."""

    stage = "surface"
    mode = Mode.provided
    method = "TSDF per tile from the provided fused points"
    comes_with = "18.6"
