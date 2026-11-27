"""Classes on faces (04b §8.2)."""

from __future__ import annotations

from avis_world.stages.base import Mode, PendingStage


class SemanticsProvided(PendingStage):
    """A weighted majority vote of the provided labelled points per face."""

    stage = "semantics"
    mode = Mode.provided
    method = "a vote of the provided labels per face"
    comes_with = "18.7"


class SemanticsFromGeometry(PendingStage):
    """Without labels or a segmenter: ground if flat, low and near the trajectory, else obstacle (04b §2.5)."""

    stage = "semantics"
    mode = Mode.compute
    method = "ground or obstacle from geometry"
    comes_with = "18.7"
