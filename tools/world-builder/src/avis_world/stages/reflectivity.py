"""Reflectivity (04b §8.3, D-255)."""

from __future__ import annotations

from avis_world.stages.base import Mode, PendingStage


class ReflectivityFromReturns(PendingStage):
    """Each face's median of its corrected lidar returns, or its class's default under 5 returns."""

    stage = "reflectivity"
    mode = Mode.compute
    method = "the median of each face's corrected lidar returns"
    comes_with = "18.7"


class ReflectivityClassDefaults(PendingStage):
    """Without lidar intensity: every face takes its class's default reflectivity."""

    stage = "reflectivity"
    mode = Mode.compute
    method = "every face's class default"
    comes_with = "18.7"
