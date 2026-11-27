"""Removal of what moves and what could move, and the actors it leaves (04b §5)."""

from __future__ import annotations

from avis_world.stages.base import Mode, PendingStage


class DynamicRemoval(PendingStage):
    """Removes points inside provided boxes and points that free-space carving finds transient (D-268).

    ``parameters["methods"]`` lists the methods the plan kept (``boxes``, ``free_space``).
    """

    stage = "dynamic_removal"
    mode = Mode.provided
    method = "points in the provided boxes"
    comes_with = "18.5"


class DynamicRemovalComputed(PendingStage):
    """Without boxes: only what free-space carving finds; parked objects stay (04b §5)."""

    stage = "dynamic_removal"
    mode = Mode.compute
    method = "no boxes"
    comes_with = "18.5"


class ActorsFromBoxes(PendingStage):
    """Moving boxes become recorded actors with their tracks, parked ones stationary actors (04a §7)."""

    stage = "actors"
    mode = Mode.provided
    method = "recorded and stationary actors from the provided boxes"
    comes_with = "18.5"
