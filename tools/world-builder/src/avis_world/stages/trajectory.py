"""Trajectory (04b §4). Milestone 1 uses the provided poses; the compute path is milestone 3's (task 23)."""

from __future__ import annotations

from avis_world.stages.base import Mode, PendingStage


class TrajectoryProvided(PendingStage):
    stage = "trajectory"
    mode = Mode.provided
    method = "the pack's pose stream as it is, with its quality"
    comes_with = "18.5"
