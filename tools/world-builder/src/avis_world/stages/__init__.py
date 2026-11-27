"""The pipeline's stages (04b §1) and the implementations milestone 1 has.

``IMPLEMENTATIONS`` maps a stage and an implementation key (a mode, or ``mode:variant``) to its class.
The plan step looks implementations up here; for a key that isn't here, ``LATER`` names what brings
it, and the plan fails before anything runs.
"""

from avis_world.stages.base import BuildContext, Input, Mode, PendingStage, Stage
from avis_world.stages.classes import SemanticsFromGeometry, SemanticsProvided
from avis_world.stages.clocks import CalibrationProvided, DeskewInstantaneous, TimeSyncProvided
from avis_world.stages.dynamic_removal import ActorsFromBoxes, DynamicRemoval, DynamicRemovalComputed
from avis_world.stages.reflectivity import ReflectivityClassDefaults, ReflectivityFromReturns
from avis_world.stages.surface import TsdfFromFusedPoints
from avis_world.stages.textures import TexturesOff
from avis_world.stages.trajectory import TrajectoryProvided

# The pipeline's stages in the order they run (04b §1)
STAGES = (
    "time_sync", "calibration", "deskew", "trajectory", "dynamic_removal", "actors", "surface",
    "semantics", "reflectivity", "textures",
)

IMPLEMENTATIONS: dict[tuple[str, str], type[Stage]] = {
    ("time_sync", "provided"): TimeSyncProvided,
    ("calibration", "provided"): CalibrationProvided,
    ("deskew", "compute:instantaneous"): DeskewInstantaneous,
    ("trajectory", "provided"): TrajectoryProvided,
    ("dynamic_removal", "provided"): DynamicRemoval,
    ("dynamic_removal", "compute"): DynamicRemovalComputed,
    ("actors", "provided"): ActorsFromBoxes,
    ("surface", "provided:tsdf"): TsdfFromFusedPoints,
    ("semantics", "provided"): SemanticsProvided,
    ("semantics", "compute:geometry"): SemanticsFromGeometry,
    ("reflectivity", "compute"): ReflectivityFromReturns,
    ("reflectivity", "compute:class_defaults"): ReflectivityClassDefaults,
    ("textures", "off"): TexturesOff,
}

MILESTONE_2 = "milestone 2 (task 22)"
MILESTONE_3 = "milestone 3 (task 23)"
MILESTONE_4 = "milestone 4 (task 24)"

# What isn't implemented yet, and what brings it
LATER: dict[tuple[str, str], str] = {
    ("calibration", "compute"): "the target-based calibration tool, which waits for the rig (D-266)",
    ("actors", "compute"): MILESTONE_4,
    ("actors", "refine"): MILESTONE_4,
    ("textures", "compute"): MILESTONE_2,
}


def implementation(stage: str, key: str) -> type[Stage] | None:
    return IMPLEMENTATIONS.get((stage, key))


def later(stage: str, key: str) -> str:
    """What brings an implementation that isn't here: milestone 3 (the compute path) unless ``LATER`` says otherwise."""
    return LATER.get((stage, key), MILESTONE_3)


__all__ = [
    "BuildContext", "IMPLEMENTATIONS", "Input", "LATER", "Mode", "PendingStage", "STAGES", "Stage", "implementation", "later",
]
