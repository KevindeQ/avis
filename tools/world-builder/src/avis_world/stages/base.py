"""The stage interface (04b §2.4): one class per stage and way of running it.

A ``Stage`` declares its ``inputs`` (the channels and products it reads) and its ``mode``, and
``run(context)`` does the work. The plan step (``plan.py``) picks one implementation per stage before
anything runs; milestone 3 adds ``compute`` implementations by registering more classes, without
changing the pipeline. An implementation that belongs to milestone 1 but whose task hasn't been done
yet names that task in ``comes_with``: the plan shows it, and ``build`` refuses to start rather than
fail half-way.
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass, field
from enum import StrEnum
import logging
from pathlib import Path
from typing import ClassVar, TYPE_CHECKING

from avis_world.parallel import TilePool

if TYPE_CHECKING:
    from avis_world.plan import Plan
    from avis_world.recording import Recording


logger = logging.getLogger("avis_world")


class Mode(StrEnum):
    """A stage's mode (04b §2.4); ``off`` only for what a configuration can switch off (textures)."""

    provided = "provided"  # use the provided product; fail if absent
    refine = "refine"  # start from it and improve it, reporting the change
    compute = "compute"  # ignore it
    auto = "auto"  # provided if it exists, else compute (the default)
    off = "off"


@dataclass(frozen=True)
class Input:
    """Something a stage reads: a ``product`` (04b §2.2), a ``channel`` of a sensor, or the ``rig``."""

    kind: str  # product | channel | rig | stage
    name: str  # poses, velodyne.intensity, rig.yaml, trajectory

    def __str__(self) -> str:
        return self.name


def product(name: str) -> Input:
    return Input("product", name)


def channel(name: str) -> Input:
    return Input("channel", name)


def stage_output(name: str) -> Input:
    return Input("stage", name)


RIG = Input("rig", "rig.yaml")


@dataclass
class BuildContext:
    """What a build hands from stage to stage: the recording, the plan, each stage's results by stage name,
    the settings each stage used (for the world's manifest, 04b §6.2) and the warnings it gave."""

    recording: Recording
    plan: Plan | None
    output: Path
    threads: int = 1  # worker processes across tiles (04b §10); the result doesn't depend on it
    results: dict[str, object] = field(default_factory=dict)
    settings: dict[str, dict] = field(default_factory=dict)
    warnings: list[str] = field(default_factory=list)
    _pool: TilePool | None = field(default=None, repr=False)

    @property
    def pool(self) -> TilePool:
        if self._pool is None:
            self._pool = TilePool(self.threads)
        return self._pool

    def close(self) -> None:
        """Stops the workers, if any were started."""
        if self._pool is not None:
            self._pool.close()

    def warn(self, stage: str, message: str) -> None:
        logger.warning("%s: %s", stage, message)
        self.warnings.append(f"{stage}: {message}")


class Stage(ABC):
    """One way of running one stage. Subclasses set the class variables and implement ``run``."""

    stage: ClassVar[str]  # the pipeline stage: trajectory, dynamic_removal, …
    mode: ClassVar[Mode]
    method: ClassVar[str]  # what it does, in a few words (the plan prints it)
    comes_with: ClassVar[str | None] = None  # the milestone-1 task that implements run(), until it's done

    def __init__(self, inputs: tuple[Input, ...], parameters: dict | None = None):
        self.inputs = inputs
        self.parameters = dict(parameters or {})

    @property
    def ready(self) -> bool:
        return self.comes_with is None

    @abstractmethod
    def run(self, context: BuildContext) -> None: ...


class PendingStage(Stage):
    """A milestone-1 implementation whose task is still to come; ``build`` never runs it (it stops before)."""

    def run(self, context: BuildContext) -> None:
        raise NotImplementedError(f"{self.stage} ({self.method}) comes with task {self.comes_with}")
