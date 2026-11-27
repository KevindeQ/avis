"""The pipeline configuration and the plan step (04b §2.4, §2.5, §11).

A **pipeline configuration** names the canonical recording (the sequence pack an adapter wrote), the
rig mapping (which of the rig's sensors the stages use) and a mode plus parameters per stage. The
**plan** decides, before anything runs, what every stage will do and why: the provided product it
uses, the fallback it takes, or that it's unavailable. ``avis-world plan`` prints it; ``build`` makes
the same plan and refuses to start while it has errors.

The rules:
- ``auto`` (the default) is ``provided`` when the recording provides the stage's product, else ``compute``.
- ``provided`` and ``refine`` fail in the plan when the product is absent.
- A ``compute`` implementation that doesn't exist yet fails in the plan, naming the milestone that
  brings it. Only where nothing explicit asked for it (``auto``, or a parameter left out) does the plan
  step down to 04b §2.5's next fallback instead, and say so: a geometric ground/obstacle split for
  classes without a segmenter, instantaneous sweeps without per-point time, no actors without boxes.
- An implementation that milestone 1 has but whose task is still to come is shown with that task;
  ``build`` refuses to start until it's done, so a build never fails half-way.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
from pathlib import Path

import xxhash
import yaml

from avis_world.class_table import load_class_table
from avis_world.recording import Recording, Sensor, load_recording
from avis_world.removal import movable_class_ids
from avis_world.stages import STAGES, implementation, later
from avis_world.stages.base import RIG, Input, Mode, Stage, channel, product, stage_output
from avis_world.surface import DEFAULT_VOXEL

CONFIGURATION_VERSION = 1
MODES = (Mode.provided, Mode.refine, Mode.compute, Mode.auto)
REMOVAL_METHODS = ("boxes", "free_space", "segmenter")
POINT_TIMES = ("time_offset", "azimuth", "instantaneous")  # best first (04b §2.5)
SURFACE_METHODS = ("tsdf", "poisson")

# Per stage: the modes it accepts and the parameters it knows; textures is a switch (``appearance.textures``)
_STAGE_KEYS: dict[str, tuple[tuple[Mode, ...], tuple[str, ...]]] = {
    "time_sync": (MODES, ()),
    "calibration": (MODES, ()),
    "deskew": ((Mode.compute, Mode.auto), ("point_time",)),
    "trajectory": (MODES, ("method", "initial_guess")),
    "dynamic_removal": (MODES, ("methods", "movable_classes")),
    "actors": (MODES, ()),
    "surface": (MODES, ("method", "voxel")),
    "semantics": (MODES, ()),
    "reflectivity": ((Mode.compute, Mode.auto), ()),
}
_APPEARANCE_KEYS = ("textures", "semantics", "reflectivity")


class ConfigurationError(ValueError):
    pass


class PlanError(Exception):
    """The plan has errors; ``plan`` carries it, so the caller can still print it."""

    def __init__(self, plan: Plan):
        super().__init__("; ".join(plan.errors))
        self.plan = plan


# ---------------------------------------------------------------------------------------------------
# Configuration


@dataclass(frozen=True)
class StageConfiguration:
    mode: Mode = Mode.auto
    parameters: dict = field(default_factory=dict)


@dataclass(frozen=True)
class RigMapping:
    """Which of the rig's sensors the stages use; None means every packed sensor of that kind (the first INS)."""

    lidars: tuple[str, ...] | None = None
    ins: str | None = None
    cameras: tuple[str, ...] | None = None


@dataclass
class PipelineConfiguration:
    name: str
    path: Path | None
    adapter: str | None
    pack: Path
    rig: RigMapping
    stages: dict[str, StageConfiguration]
    textures: bool
    references: dict
    world: dict = field(default_factory=dict)  # optional id, name, licence of the pack (04a appendix B)
    digest: str = "0" * 16  # xxh3 of the configuration as parsed (the manifest's configuration_hash)

    def stage(self, name: str) -> StageConfiguration:
        return self.stages.get(name, StageConfiguration())


def load_configuration(path: Path) -> PipelineConfiguration:
    path = Path(path)
    with open(path, encoding="utf-8") as file:
        document = yaml.safe_load(file)
    return parse_configuration(document, base=path.parent, name=path.stem, path=path)


def parse_configuration(document, base: Path, name: str, path: Path | None = None) -> PipelineConfiguration:
    where = str(path) if path else name
    if not isinstance(document, dict):
        raise ConfigurationError(f"{where}: expected a mapping at the top level")
    _check_keys(document, ("avis_pipeline", "name", "source", "rig", "references", "stages", "world"), where)
    if document.get("avis_pipeline") != CONFIGURATION_VERSION:
        raise ConfigurationError(f"{where}: expected avis_pipeline: {CONFIGURATION_VERSION}")

    source = document.get("source")
    if not isinstance(source, dict):
        raise ConfigurationError(f"{where}: source must be a mapping (adapter, and pack or packs plus sequence)")
    _check_keys(source, ("adapter", "pack", "packs", "sequence"), f"{where}: source")
    if "pack" in source:
        pack = Path(str(source["pack"]))
    elif "packs" in source and "sequence" in source:
        pack = Path(str(source["packs"])) / str(source["sequence"])
    else:
        raise ConfigurationError(f"{where}: source needs pack, or packs and sequence (dt ingest's output and sequence)")
    if not pack.is_absolute():
        pack = base / pack

    rig = document.get("rig") or {}
    _check_keys(rig, ("lidars", "ins", "cameras"), f"{where}: rig")
    mapping = RigMapping(
        lidars=_names(rig, "lidars", where), ins=str(rig["ins"]) if rig.get("ins") is not None else None,
        cameras=_names(rig, "cameras", where))

    stages: dict[str, StageConfiguration] = {}
    textures = False
    entries = dict(document.get("stages") or {})
    appearance = entries.pop("appearance", None) or {}
    _check_keys(appearance, _APPEARANCE_KEYS, f"{where}: stages.appearance")
    if "textures" in appearance:
        if not isinstance(appearance["textures"], bool):
            raise ConfigurationError(f"{where}: stages.appearance.textures must be true or false")
        textures = appearance["textures"]
    for stage in ("semantics", "reflectivity"):
        if stage in appearance:
            entries.setdefault(stage, {"mode": appearance[stage]})
    for stage, entry in entries.items():
        if stage not in _STAGE_KEYS:
            raise ConfigurationError(f"{where}: unknown stage {stage!r}; stages: {', '.join(list(_STAGE_KEYS) + ['appearance'])}")
        stages[stage] = _stage_configuration(stage, entry or {}, f"{where}: stages.{stage}")
    for stage in _STAGE_KEYS:
        stages.setdefault(stage, _stage_configuration(stage, {}, f"{where}: stages.{stage}"))

    references = document.get("references") or {}
    if not isinstance(references, dict):
        raise ConfigurationError(f"{where}: references must be a mapping")
    world = document.get("world") or {}
    if not isinstance(world, dict):
        raise ConfigurationError(f"{where}: world must be a mapping (id, name, licence)")
    _check_keys(world, ("id", "name", "licence"), f"{where}: world")
    world = {key: str(value) for key, value in world.items()}
    digest = xxhash.xxh3_64_hexdigest(json.dumps(document, sort_keys=True, default=str).encode())
    return PipelineConfiguration(
        name=str(document.get("name", name)), path=path, adapter=source.get("adapter"), pack=pack, rig=mapping,
        stages=stages, textures=textures, references=dict(references), world=world, digest=digest)


def _stage_configuration(stage: str, entry: dict, where: str) -> StageConfiguration:
    if not isinstance(entry, dict):
        raise ConfigurationError(f"{where}: expected a mapping")
    modes, keys = _STAGE_KEYS[stage]
    _check_keys(entry, ("mode",) + keys, where)
    try:
        mode = Mode(entry.get("mode", "auto"))
    except ValueError:
        mode = None
    if mode not in modes:
        raise ConfigurationError(f"{where}: mode must be one of {', '.join(m.value for m in modes)}")
    parameters = {key: entry[key] for key in keys if key in entry}

    if stage == "deskew" and "point_time" in parameters and parameters["point_time"] not in POINT_TIMES:
        raise ConfigurationError(f"{where}: point_time must be one of {', '.join(POINT_TIMES)}")
    if stage == "dynamic_removal":
        methods = parameters.get("methods", ["boxes", "free_space"])
        if not isinstance(methods, list) or not methods or any(method not in REMOVAL_METHODS for method in methods):
            raise ConfigurationError(f"{where}: methods must be a list drawn from {', '.join(REMOVAL_METHODS)}")
        parameters["methods"] = list(dict.fromkeys(methods))
        parameters.setdefault("movable_classes", "default")
    if stage == "surface":
        method = parameters.setdefault("method", "tsdf")
        if method not in SURFACE_METHODS:
            raise ConfigurationError(f"{where}: method must be one of {', '.join(SURFACE_METHODS)}")
        parameters["voxel"] = _voxel(parameters.get("voxel") or {}, where)
    return StageConfiguration(mode=mode, parameters=parameters)


def _voxel(entry: dict, where: str) -> dict[str, float]:
    if not isinstance(entry, dict):
        raise ConfigurationError(f"{where}: voxel must be a mapping of near, middle, far")
    _check_keys(entry, tuple(DEFAULT_VOXEL), f"{where}.voxel")
    voxel = {band: _metres(entry.get(band, default), f"{where}.voxel.{band}") for band, default in DEFAULT_VOXEL.items()}
    if not 0.0 < voxel["near"] <= voxel["middle"] <= voxel["far"]:
        raise ConfigurationError(f"{where}: voxel sizes must be positive and grow from near to far")
    return voxel


def _metres(value, where: str) -> float:
    """A length: a number of metres, or a string such as ``0.05m``."""
    text = str(value).strip()
    if text.endswith("m"):
        text = text[:-1].strip()
    try:
        return float(text)
    except ValueError:
        raise ConfigurationError(f"{where}: {value!r} isn't a length in metres") from None


def _names(entry: dict, key: str, where: str) -> tuple[str, ...] | None:
    if entry.get(key) is None:
        return None
    if not isinstance(entry[key], list):
        raise ConfigurationError(f"{where}: rig.{key} must be a list of sensor ids")
    return tuple(str(name) for name in entry[key])


def _check_keys(entry, allowed: tuple[str, ...], where: str):
    if not isinstance(entry, dict):
        raise ConfigurationError(f"{where}: expected a mapping")
    unknown = sorted(set(entry) - set(allowed))
    if unknown:
        raise ConfigurationError(f"{where}: unknown keys {', '.join(map(str, unknown))}; known: {', '.join(allowed)}")


# ---------------------------------------------------------------------------------------------------
# The plan


@dataclass
class StagePlan:
    """What one stage will do: its mode, its implementation and inputs, and why."""

    stage: str
    configured: str  # the configured mode (or textures' switch)
    mode: Mode | None = None
    method: str = ""
    implementation: type[Stage] | None = None
    inputs: tuple[Input, ...] = ()
    parameters: dict = field(default_factory=dict)
    reasons: list[str] = field(default_factory=list)
    fallbacks: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    error: str | None = None

    @property
    def skipped(self) -> bool:
        """Nothing to do (no lidar to deskew, no actors); not an error."""
        return self.error is None and self.implementation is None

    @property
    def comes_with(self) -> str | None:
        return self.implementation.comes_with if self.implementation else None

    def make(self) -> Stage:
        return self.implementation(self.inputs, self.parameters)


@dataclass
class Plan:
    configuration: PipelineConfiguration
    recording: Recording
    lidars: list[Sensor]
    ins: Sensor | None
    cameras: list[Sensor]
    stages: list[StagePlan]
    warnings: list[str] = field(default_factory=list)
    problems: list[str] = field(default_factory=list)  # errors outside a stage (the rig mapping)

    @property
    def errors(self) -> list[str]:
        return self.problems + [f"{stage.stage}: {stage.error}" for stage in self.stages if stage.error]

    @property
    def pending(self) -> list[StagePlan]:
        """Stages whose milestone-1 implementation is still to come."""
        return [stage for stage in self.stages if stage.comes_with]

    def stage(self, name: str) -> StagePlan:
        return next(stage for stage in self.stages if stage.stage == name)


def make_plan(configuration: PipelineConfiguration, pack: Path | None = None) -> Plan:
    """The plan of ``configuration`` on its recording (or on ``pack``). Errors are collected in ``Plan.errors``."""
    recording = load_recording(pack or configuration.pack)
    planner = _Planner(configuration, recording)
    return planner.plan()


def check_plan(plan: Plan) -> Plan:
    if plan.errors:
        raise PlanError(plan)
    return plan


class _Planner:
    def __init__(self, configuration: PipelineConfiguration, recording: Recording):
        self.configuration = configuration
        self.recording = recording
        self.problems: list[str] = []
        self.warnings: list[str] = []
        self.lidars = self._select("lidar", configuration.rig.lidars)
        inses = self._select("ins", (configuration.rig.ins,) if configuration.rig.ins else None)
        self.ins = inses[0] if inses else None
        self.cameras = self._select("camera", configuration.rig.cameras)

    def plan(self) -> Plan:
        configuration, recording = self.configuration, self.recording
        if configuration.adapter and configuration.adapter != recording.adapter:
            self.warnings.append(f"the configuration names adapter {configuration.adapter}, "
                                 f"but the recording was written by {recording.adapter}; stages don't depend on it")
        if not recording.has_rig:
            self.warnings.append("the recording has no rig.yaml")
        stages = [getattr(self, f"_{name}")(StagePlan(name, self._configured(name))) for name in STAGES]
        return Plan(configuration=configuration, recording=recording, lidars=self.lidars, ins=self.ins,
                    cameras=self.cameras, stages=stages, warnings=self.warnings, problems=self.problems)

    def _configured(self, stage: str) -> str:
        if stage == "textures":
            return "on" if self.configuration.textures else "off"
        return self.configuration.stage(stage).mode.value

    def _select(self, kind: str, names: tuple[str, ...] | None) -> list[Sensor]:
        sensors = self.recording.sensors
        if names is None:
            selected = self.recording.sensors_of_kind(kind)
            return selected[:1] if kind == "ins" else selected
        selected = []
        for name in names:
            sensor = sensors.get(name)
            if sensor is None:
                self.problems.append(f"rig mapping: the rig has no sensor {name}")
            elif sensor.kind != kind:
                self.problems.append(f"rig mapping: {name} is a {sensor.kind}, not a {kind}")
            elif not sensor.packed:
                self.problems.append(f"rig mapping: {name} has no stream in the recording")
            else:
                selected.append(sensor)
        return selected

    # --- helpers

    def _product_mode(self, plan: StagePlan, mode: Mode, name: str, what: str) -> Mode | None:
        """Resolves auto, provided and refine against a product; records the reason or the error."""
        provided = self.recording.product(name) if name != "rig" else (True if self.recording.has_rig else None)
        if mode == Mode.auto:
            if provided:
                plan.reasons.append(f"auto: the recording provides {what}")
                return Mode.provided
            plan.fallbacks.append(f"auto: the recording provides no {what}, so it's computed")
            return Mode.compute
        if mode in (Mode.provided, Mode.refine) and not provided:
            plan.error = f"mode {mode.value} needs {what}, which the recording doesn't provide"
            return None
        if mode == Mode.compute and provided:
            plan.reasons.append(f"compute: ignores the provided {what}")
        return mode

    def _caveats(self, plan: StagePlan, name: str):
        product_ = self.recording.product(name)
        if product_:
            plan.reasons.append(f"{name} from {product_.source}")
            plan.reasons.extend(f"caveat: {caveat}" for caveat in product_.caveats)

    def _use(self, plan: StagePlan, mode: Mode, key: str, inputs: tuple[Input, ...], parameters: dict | None = None,
             unavailable: str = "") -> bool:
        """Sets the implementation for ``key``, or the error naming what brings it."""
        cls = implementation(plan.stage, key)
        plan.mode = mode
        if cls is None:
            plan.error = f"{unavailable or key} isn't implemented until {later(plan.stage, key)}"
            return False
        plan.implementation, plan.method = cls, cls.method
        plan.inputs = inputs
        plan.parameters = dict(parameters or {})
        return True

    def _lidar_inputs(self, suffix: str = "") -> tuple[Input, ...]:
        return tuple(channel(sensor.id + suffix) for sensor in self.lidars)

    # --- the stages, in pipeline order

    def _time_sync(self, plan: StagePlan) -> StagePlan:
        mode = self._product_mode(plan, self.configuration.stage("time_sync").mode, "rig", "the rig's clocks (rig.yaml)")
        if mode is None:
            return plan
        if mode == Mode.provided:
            unknown = [sensor.id for sensor in self.recording.sensors.values() if sensor.time_source == "unknown" and sensor.packed]
            if unknown:
                plan.warnings.append(f"time source unknown for {', '.join(unknown)}; their timestamps are taken as they are")
        self._use(plan, mode, mode.value, (RIG,), unavailable=f"estimating clock offsets ({mode.value})")
        return plan

    def _calibration(self, plan: StagePlan) -> StagePlan:
        mode = self._product_mode(plan, self.configuration.stage("calibration").mode, "rig", "the rig's calibration (rig.yaml)")
        if mode is not None:
            self._use(plan, mode, mode.value, (RIG,), unavailable=f"calibration ({mode.value})")
        return plan

    def _deskew(self, plan: StagePlan) -> StagePlan:
        configured = self.configuration.stage("deskew").parameters.get("point_time")
        plan.mode = Mode.compute
        if not self.lidars:
            plan.reasons.append("no lidar: nothing to deskew")
            return plan
        with_time = all("time_offset" in sensor.channels for sensor in self.lidars)
        spinning = all(sensor.spinning for sensor in self.lidars)
        applicable = [time for time, ok in zip(POINT_TIMES, (with_time, spinning, True)) if ok]
        names = ", ".join(sensor.id for sensor in self.lidars)
        if configured is not None:
            if configured not in applicable:
                need = "per-point time (the time_offset channel)" if configured == "time_offset" else "a spinning lidar"
                plan.error = f"point_time {configured} needs {need}, which {names} doesn't have"
                return plan
            plan.reasons.append(f"point_time {configured}: configured")
            if configured == "instantaneous" and with_time:
                plan.warnings.append(f"{names} has per-point time, which isn't used")
            self._use(plan, Mode.compute, f"compute:{configured}", self._lidar_inputs(), {"point_time": configured},
                      unavailable=f"deskew by {configured.replace('_', ' ')}")
            return plan
        if not with_time:
            plan.fallbacks.append(f"{names} has no per-point time" + (": spread by azimuth" if spinning else ""))
        for index, point_time in enumerate(applicable):
            if implementation("deskew", f"compute:{point_time}") is not None:
                if index:
                    plan.fallbacks.append(f"deskew by {applicable[0].replace('_', ' ')} isn't implemented until "
                                          f"{later('deskew', 'compute:' + applicable[0])}; sweeps taken as {point_time}")
                if point_time == "instantaneous":
                    plan.warnings.append("up to the distance driven in one sweep of smearing (04b 2.5)")
                self._use(plan, Mode.compute, f"compute:{point_time}", self._lidar_inputs(), {"point_time": point_time})
                return plan
        return plan  # unreachable: instantaneous is always implemented

    def _trajectory(self, plan: StagePlan) -> StagePlan:
        configuration = self.configuration.stage("trajectory")
        mode = self._product_mode(plan, configuration.mode, "poses", "poses")
        if mode is None:
            return plan
        if mode == Mode.provided:
            self._caveats(plan, "poses")
            self._use(plan, mode, "provided", (product("poses"),))
        else:
            inputs = self._lidar_inputs() + ((channel(self.ins.id),) if self.ins else ())
            if not self.recording.sensors_of_kind("gnss") and self.ins is None:
                plan.fallbacks.append("no GNSS: a private ENU frame outside the index, marked unreferenced")
            self._use(plan, mode, mode.value, inputs, configuration.parameters, unavailable=f"computing poses ({mode.value})")
        return plan

    def _dynamic_removal(self, plan: StagePlan) -> StagePlan:
        configuration = self.configuration.stage("dynamic_removal")
        mode, methods = configuration.mode, configuration.parameters["methods"]
        try:
            movable_class_ids(configuration.parameters["movable_classes"], load_class_table())
        except ValueError as error:
            plan.error = str(error)
            return plan
        boxes = self.recording.product("boxes") is not None
        kept = []
        if mode == Mode.refine:
            plan.mode = mode
            plan.error = f"refining the provided boxes isn't implemented until {later('dynamic_removal', 'refine')}"
            return plan
        if "boxes" in methods:
            if mode == Mode.compute:
                plan.reasons.append("compute: ignores the provided boxes")
            elif boxes:
                plan.reasons.append(("auto: " if mode == Mode.auto else "") + "points in the provided boxes, with a margin")
                self._caveats(plan, "boxes")
                kept.append("boxes")
            elif mode == Mode.provided:
                plan.error = "mode provided needs boxes, which the recording doesn't provide"
                return plan
            else:
                plan.fallbacks.append("auto: no boxes provided; free-space carving for what moved (04b 2.5)")
        elif mode == Mode.provided:
            plan.error = "mode provided uses the provided boxes, but methods doesn't list boxes"
            return plan
        if "free_space" in methods:
            if self.lidars:
                plan.reasons.append(f"free-space carving with {', '.join(sensor.id for sensor in self.lidars)}")
                kept.append("free_space")
            elif mode == Mode.auto:
                plan.fallbacks.append("free-space carving needs a lidar, and the recording has none")
            else:
                plan.error = "free-space carving needs a lidar, and the recording has none"
                return plan
        if "segmenter" in methods:
            plan.mode = Mode.compute
            plan.error = f"removal by a segmenter isn't implemented until {later('dynamic_removal', 'method:segmenter')}"
            return plan
        if "boxes" not in kept:
            plan.warnings.append("no boxes and no segmenter: parked objects stay in the mesh, and their tiles are flagged (04b 5)")
        resolved = Mode.provided if "boxes" in kept else Mode.compute
        if not kept:
            plan.mode = resolved
            plan.warnings.append("no removal method applies: nothing is removed")
            return plan
        inputs = ((product("boxes"),) if "boxes" in kept else ()) + (
            self._lidar_inputs() + (stage_output("trajectory"),) if "free_space" in kept else ())
        self._use(plan, resolved, resolved.value, inputs,
                  {"methods": kept, "movable_classes": configuration.parameters["movable_classes"]})
        plan.method = " and ".join({"boxes": "points in the provided boxes", "free_space": "free-space carving"}[m] for m in kept)
        return plan

    def _actors(self, plan: StagePlan) -> StagePlan:
        configured = self.configuration.stage("actors").mode
        mode = self._product_mode(plan, configured, "boxes", "boxes")
        if mode is None:
            return plan
        if mode == Mode.provided:
            movable = self.configuration.stage("dynamic_removal").parameters["movable_classes"]
            self._use(plan, mode, "provided", (product("boxes"), stage_output("trajectory")), {"movable_classes": movable})
        elif configured == Mode.auto and implementation("actors", "compute") is None:
            plan.mode = Mode.compute
            plan.fallbacks[-1] = f"auto: no boxes provided, and a detector and tracker come with {later('actors', 'compute')}: no actors"
        else:
            self._use(plan, mode, mode.value, self._lidar_inputs(), unavailable="actors from a detector and tracker")
        return plan

    def _surface(self, plan: StagePlan) -> StagePlan:
        configuration = self.configuration.stage("surface")
        method = configuration.parameters["method"]
        mode = self._product_mode(plan, configuration.mode, "fused_points", "fused points")
        if mode is None:
            return plan
        if mode == Mode.provided:
            self._caveats(plan, "fused_points")
            inputs = (product("fused_points"), stage_output("dynamic_removal"), stage_output("trajectory"))
        else:
            inputs = self._lidar_inputs() + (stage_output("deskew"), stage_output("trajectory"), stage_output("dynamic_removal"))
        source = "the provided fused points" if mode == Mode.provided else "the raw sweeps"
        if self._use(plan, mode, f"{mode.value}:{method}", inputs, configuration.parameters,
                     unavailable=f"{method.upper() if method == 'tsdf' else method} from {source}"):
            voxel = configuration.parameters["voxel"]
            plan.reasons.append(f"voxels {voxel['near']} m to 15 m, {voxel['middle']} m to 40 m, {voxel['far']} m beyond (04b 6.2)")
        return plan

    def _semantics(self, plan: StagePlan) -> StagePlan:
        configured = self.configuration.stage("semantics").mode
        mode = self._product_mode(plan, configured, "labels", "labels")
        if mode is None:
            return plan
        if mode == Mode.provided:
            self._caveats(plan, "labels")
            self._use(plan, mode, "provided", (product("labels"), stage_output("surface")))
        elif configured == Mode.auto and implementation("semantics", "compute") is None:
            plan.fallbacks.append(f"no segmenter until {later('semantics', 'compute')}: drivable surface from geometry "
                                  "(flat, low, near the trajectory), coarser classes (04b 2.5)")
            self._use(plan, Mode.compute, "compute:geometry", (stage_output("surface"), stage_output("trajectory")))
        else:
            self._use(plan, mode, mode.value, (stage_output("surface"),), unavailable="classes from a segmenter")
        return plan

    def _reflectivity(self, plan: StagePlan) -> StagePlan:
        with_intensity = [sensor for sensor in self.lidars if "intensity" in sensor.channels]
        if with_intensity:
            names = ", ".join(sensor.id for sensor in with_intensity)
            plan.reasons.append(f"returns of {names} corrected with the rig's intensity model (D-255)")
            for sensor in with_intensity:
                if "intensity_model" not in sensor.properties:
                    plan.warnings.append(f"{sensor.id} has no intensity model in the rig; its intensities are taken as reflectance")
            others = [sensor.id for sensor in self.lidars if sensor not in with_intensity]
            if others:
                plan.warnings.append(f"{', '.join(others)} has no intensity and doesn't contribute")
            self._use(plan, Mode.compute, "compute",
                      tuple(channel(f"{sensor.id}.intensity") for sensor in with_intensity) + (RIG, stage_output("surface")))
        else:
            plan.fallbacks.append("no lidar intensity: every face takes its class's default reflectivity")
            self._use(plan, Mode.compute, "compute:class_defaults", (stage_output("semantics"),))
        return plan

    def _textures(self, plan: StagePlan) -> StagePlan:
        if not self.configuration.textures:
            plan.reasons.append("textures: false")
            self._use(plan, Mode.off, "off", ())
        elif not self.cameras:
            plan.fallbacks.append("no cameras: untextured mesh, coloured by class (04b 2.5)")
            self._use(plan, Mode.off, "off", ())
        else:
            self._use(plan, Mode.compute, "compute", tuple(channel(sensor.id) for sensor in self.cameras),
                      unavailable="textures from the cameras")
        return plan


# ---------------------------------------------------------------------------------------------------
# Printing


def format_plan(plan: Plan) -> str:
    configuration, recording = plan.configuration, plan.recording
    lines = [f"Plan {configuration.name}" + (f" ({configuration.path})" if configuration.path else "")]
    lines.append(f"Recording {recording.name} by adapter {recording.adapter}, at {recording.directory}")
    sensors = plan.lidars + ([plan.ins] if plan.ins else []) + plan.cameras
    lines.append("  sensors used: " + ("; ".join(sensor.describe() for sensor in sensors) or "none"))
    unused = [sensor.id for sensor in recording.sensors.values() if sensor not in sensors]
    if unused:
        lines.append("  not used: " + ", ".join(unused))
    lines.append("  products: " + (", ".join(recording.products) or "none"))
    if configuration.references:
        lines.append("  references: " + ", ".join(f"{key} ({value})" for key, value in configuration.references.items()))
    lines.extend(f"  warning: {warning}" for warning in plan.warnings)
    lines.extend(f"  error: {problem}" for problem in plan.problems)
    lines.append("")
    width = max(len(name) for name in STAGES)
    for stage in plan.stages:
        mode = stage.mode.value if stage.mode else "-"
        if stage.error:
            what = f"ERROR: {stage.error}"
        elif stage.skipped:
            what = "skipped"
        else:
            what = stage.method + (f" [comes with task {stage.comes_with}]" if stage.comes_with else "")
        configured = stage.configured if stage.configured == mode or not stage.mode else f"{stage.configured} -> {mode}"
        lines.append(f"{stage.stage:<{width}}  {configured:<18}  {what}")
        indent = " " * (width + 2)
        lines.extend(f"{indent}{reason}" for reason in stage.reasons)
        lines.extend(f"{indent}fallback: {fallback}" for fallback in stage.fallbacks)
        lines.extend(f"{indent}warning: {warning}" for warning in stage.warnings)
        if stage.inputs:
            lines.append(f"{indent}reads: {', '.join(map(str, stage.inputs))}")
    lines.append("")
    if plan.errors:
        lines.append(f"{len(plan.errors)} error(s): the plan can't run")
    elif plan.pending:
        tasks = sorted({stage.comes_with for stage in plan.pending})
        lines.append(f"The plan is valid; building needs the stages of task {', '.join(tasks)}")
    else:
        lines.append("The plan is valid")
    return "\n".join(lines) + "\n"
