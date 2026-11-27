"""The pipeline configuration, the stage modes and fallbacks, and the plan step (task 18.4, 04b §2.4, §2.5, §11)."""

from dataclasses import replace
from pathlib import Path

import pytest
import yaml

from avis_world import cli
from avis_world.plan import (
    ConfigurationError, PlanError, RigMapping, StageConfiguration, check_plan, format_plan, load_configuration,
    make_plan, parse_configuration,
)
from avis_world.recording import RecordingError, load_recording
from avis_world.stages import IMPLEMENTATIONS, LATER, STAGES, BuildContext, Mode
from avis_world.stages.base import PendingStage
from conftest import REPOSITORY_ROOT, TOOL_ROOT
from recordings import write_recording

KITTI360_PROVIDED = TOOL_ROOT / "configurations" / "kitti360_provided.yaml"
FIXTURE = REPOSITORY_ROOT / "tests" / "data" / "dataset" / "straight_drive"


@pytest.fixture(scope="module")
def kitti360_provided():
    return load_configuration(KITTI360_PROVIDED)


def plan_for(configuration, directory: Path, **recording):
    return make_plan(configuration, pack=write_recording(directory, **recording))


def configured(base: dict | None = None, **stages) -> object:
    """A configuration with the given stages (``name={...}``)."""
    document = {"avis_pipeline": 1, "source": {"pack": "recording"}, "stages": stages}
    document.update(base or {})
    return parse_configuration(document, base=Path("."), name="test")


def modes(plan) -> dict:
    return {stage.stage: (stage.mode, stage.implementation.__name__ if stage.implementation else None) for stage in plan.stages}


# --- kitti360_provided


def test_kitti360_provided_names_its_source_and_stages(kitti360_provided):
    assert kitti360_provided.name == "kitti360_provided"
    assert kitti360_provided.adapter == "kitti360"
    assert kitti360_provided.pack == Path("D:/Data/avis/packs/2013_05_28_drive_0000_sync")
    assert kitti360_provided.rig == RigMapping(lidars=("velodyne",), ins="oxts", cameras=None)
    assert kitti360_provided.textures is False
    assert kitti360_provided.stage("trajectory").mode == Mode.provided
    assert kitti360_provided.stage("semantics").mode == Mode.provided
    assert kitti360_provided.stage("surface").mode == Mode.auto
    assert kitti360_provided.stage("surface").parameters["voxel"] == {"near": 0.05, "middle": 0.08, "far": 0.16}
    assert kitti360_provided.stage("dynamic_removal").parameters["methods"] == ["boxes", "free_space"]


def test_kitti360_provided_uses_every_provided_product(kitti360_provided, tmp_path):
    plan = check_plan(plan_for(kitti360_provided, tmp_path))
    assert modes(plan) == {
        "time_sync": (Mode.provided, "TimeSyncProvided"),
        "calibration": (Mode.provided, "CalibrationProvided"),
        "deskew": (Mode.compute, "DeskewInstantaneous"),
        "trajectory": (Mode.provided, "TrajectoryProvided"),
        "dynamic_removal": (Mode.provided, "DynamicRemoval"),
        "actors": (Mode.provided, "ActorsFromBoxes"),
        "surface": (Mode.provided, "TsdfFromFusedPoints"),
        "semantics": (Mode.provided, "SemanticsProvided"),
        "reflectivity": (Mode.compute, "ReflectivityFromReturns"),
        "textures": (Mode.off, "TexturesOff"),
    }
    assert plan.stage("dynamic_removal").parameters["methods"] == ["boxes", "free_space"]
    assert [str(i) for i in plan.stage("dynamic_removal").inputs] == ["boxes", "velodyne", "trajectory"]
    assert [sensor.id for sensor in plan.lidars] == ["velodyne"] and plan.ins.id == "oxts"
    assert not plan.warnings
    assert sorted({stage.comes_with for stage in plan.pending}) == ["18.5", "18.6", "18.7"]
    text = format_plan(plan)
    assert "a caveat of poses" in text and "not used: sick" in text
    assert "The plan is valid; building needs the stages of task 18.5, 18.6, 18.7" in text


def test_kitti360_provided_without_boxes_takes_the_fallbacks(kitti360_provided, tmp_path):
    plan = check_plan(plan_for(kitti360_provided, tmp_path, products=("poses", "fused_points", "labels")))
    removal = plan.stage("dynamic_removal")
    assert (removal.mode, removal.parameters["methods"]) == (Mode.compute, ["free_space"])
    assert any("no boxes provided" in fallback for fallback in removal.fallbacks)
    assert any("parked objects stay in the mesh" in warning for warning in removal.warnings)
    actors = plan.stage("actors")
    assert actors.skipped and any("no actors" in fallback and "milestone 4" in fallback for fallback in actors.fallbacks)
    assert modes(plan)["surface"] == (Mode.provided, "TsdfFromFusedPoints")


def test_kitti360_provided_on_the_sequence_fixture(kitti360_provided):
    # The synthetic fixture (task 18.2) has poses and boxes but no fused points or labels, and its INS is called ins
    plan = make_plan(replace(kitti360_provided, rig=RigMapping(lidars=("velodyne",))), pack=FIXTURE)
    assert modes(plan)["trajectory"] == (Mode.provided, "TrajectoryProvided")
    assert modes(plan)["dynamic_removal"] == (Mode.provided, "DynamicRemoval")
    assert plan.stage("semantics").error == "mode provided needs labels, which the recording doesn't provide"
    assert "isn't implemented until milestone 3" in plan.stage("surface").error
    assert any("written by synthetic" in warning for warning in plan.warnings)
    with pytest.raises(PlanError) as raised:
        check_plan(plan)
    assert len(raised.value.plan.errors) == 2


# --- provided stages without their product


@pytest.mark.parametrize("stage, product", [
    ("trajectory", "poses"), ("surface", "fused_points"), ("semantics", "labels"), ("actors", "boxes"), ("dynamic_removal", "boxes"),
])
def test_a_provided_stage_without_its_product_fails_in_the_plan(stage, product, tmp_path):
    products = [name for name in ("poses", "boxes", "fused_points", "labels") if name != product]
    if product == "fused_points":
        products.remove("labels")
    plan = plan_for(configured(**{stage: {"mode": "provided"}}), tmp_path, products=products)
    assert plan.stage(stage).error is not None
    assert plan.stage(stage).implementation is None
    with pytest.raises(PlanError):
        check_plan(plan)


def test_refine_needs_the_product_and_isnt_implemented(tmp_path):
    plan = plan_for(configured(trajectory={"mode": "refine"}), tmp_path / "with")
    assert plan.stage("trajectory").error == "computing poses (refine) isn't implemented until milestone 3 (task 23)"
    plan = plan_for(configured(trajectory={"mode": "refine"}), tmp_path / "without", products=())
    assert "needs poses" in plan.stage("trajectory").error


def test_auto_without_poses_needs_the_compute_path(tmp_path):
    plan = plan_for(configured(), tmp_path, products=())
    stage = plan.stage("trajectory")
    assert stage.mode == Mode.compute
    assert stage.error == "computing poses (compute) isn't implemented until milestone 3 (task 23)"
    assert plan.stage("surface").error == "TSDF from the raw sweeps isn't implemented until milestone 3 (task 23)"


def test_compute_ignores_a_provided_product(tmp_path):
    plan = plan_for(configured(dynamic_removal={"mode": "compute"}, actors={"mode": "compute"}), tmp_path)
    removal = plan.stage("dynamic_removal")
    assert removal.mode == Mode.compute and removal.parameters["methods"] == ["free_space"]
    assert "compute: ignores the provided boxes" in removal.reasons
    assert plan.stage("actors").error == "actors from a detector and tracker isn't implemented until milestone 4 (task 24)"


# --- fallbacks (04b §2.5)


def test_semantics_without_labels_fall_back_to_geometry_in_auto_only(tmp_path):
    plan = plan_for(configured(), tmp_path / "auto", products=("poses", "boxes"))
    semantics = plan.stage("semantics")
    assert (semantics.mode, semantics.implementation.__name__) == (Mode.compute, "SemanticsFromGeometry")
    assert any("no segmenter" in fallback for fallback in semantics.fallbacks)
    plan = plan_for(configured(semantics={"mode": "compute"}), tmp_path / "compute")
    assert plan.stage("semantics").error == "classes from a segmenter isn't implemented until milestone 3 (task 23)"


def test_semantics_mode_can_be_given_under_appearance(tmp_path):
    configuration = configured(appearance={"semantics": "compute", "textures": False})
    assert configuration.stage("semantics").mode == Mode.compute


def test_deskew_steps_down_to_instantaneous_unless_a_point_time_is_configured(tmp_path):
    plan = plan_for(configured(), tmp_path / "time", lidar_channels=("intensity", "time_offset"))
    deskew = plan.stage("deskew")
    assert (deskew.implementation.__name__, deskew.parameters) == ("DeskewInstantaneous", {"point_time": "instantaneous"})
    assert any("time offset isn't implemented until milestone 3" in fallback for fallback in deskew.fallbacks)

    plan = plan_for(configured(), tmp_path / "azimuth")
    assert any("no per-point time: spread by azimuth" in fallback for fallback in plan.stage("deskew").fallbacks)
    assert plan.stage("deskew").implementation.__name__ == "DeskewInstantaneous"

    plan = plan_for(configured(deskew={"point_time": "time_offset"}), tmp_path / "configured", lidar_channels=("time_offset",))
    assert plan.stage("deskew").error == "deskew by time offset isn't implemented until milestone 3 (task 23)"
    plan = plan_for(configured(deskew={"point_time": "time_offset"}), tmp_path / "missing")
    assert "needs per-point time" in plan.stage("deskew").error
    plan = plan_for(configured(deskew={"point_time": "azimuth"}), tmp_path / "pushbroom", spinning=False)
    assert "needs a spinning lidar" in plan.stage("deskew").error


def test_without_a_lidar(tmp_path):
    plan = plan_for(configured(), tmp_path / "auto", lidar=False)
    assert plan.stage("deskew").skipped
    removal = plan.stage("dynamic_removal")
    assert removal.parameters["methods"] == ["boxes"]
    assert any("needs a lidar" in fallback for fallback in removal.fallbacks)
    reflectivity = plan.stage("reflectivity")
    assert reflectivity.implementation.__name__ == "ReflectivityClassDefaults"
    assert check_plan(plan)

    plan = plan_for(configured(dynamic_removal={"mode": "provided"}), tmp_path / "provided", lidar=False)
    assert plan.stage("dynamic_removal").error == "free-space carving needs a lidar, and the recording has none"

    plan = plan_for(configured(), tmp_path / "nothing", lidar=False, products=("poses", "fused_points"))
    removal = plan.stage("dynamic_removal")
    assert removal.skipped and "no removal method applies: nothing is removed" in removal.warnings


def test_reflectivity_without_intensity_takes_class_defaults(tmp_path):
    plan = plan_for(configured(), tmp_path / "none", lidar_channels=())
    assert plan.stage("reflectivity").implementation.__name__ == "ReflectivityClassDefaults"
    plan = plan_for(configured(), tmp_path / "model", intensity_model=False)
    assert any("no intensity model" in warning for warning in plan.stage("reflectivity").warnings)


def test_a_segmenter_isnt_implemented_yet(tmp_path):
    plan = plan_for(configured(dynamic_removal={"methods": ["free_space", "segmenter"]}), tmp_path)
    assert plan.stage("dynamic_removal").error == "removal by a segmenter isn't implemented until milestone 3 (task 23)"


def test_textures_are_milestone_2s(tmp_path):
    textured = configured(appearance={"textures": True})
    plan = plan_for(textured, tmp_path / "cameras", cameras=("image_00",))
    assert plan.stage("textures").error == "textures from the cameras isn't implemented until milestone 2 (task 22)"
    plan = plan_for(textured, tmp_path / "none")
    assert plan.stage("textures").mode == Mode.off
    assert any("no cameras" in fallback for fallback in plan.stage("textures").fallbacks)


def test_the_rig_mapping_selects_sensors(tmp_path):
    plan = plan_for(configured({"rig": {"lidars": ["sick"]}}), tmp_path / "unpacked")
    assert plan.problems == ["rig mapping: sick has no stream in the recording"]
    plan = plan_for(configured({"rig": {"lidars": ["oxts"], "ins": "nothing"}}), tmp_path / "wrong")
    assert plan.problems == ["rig mapping: oxts is a ins, not a lidar", "rig mapping: the rig has no sensor nothing"]
    with pytest.raises(PlanError):
        check_plan(plan)


def test_a_recording_without_a_rig_has_no_provided_calibration(tmp_path):
    directory = write_recording(tmp_path)
    manifest = yaml.safe_load((directory / "manifest.yaml").read_text(encoding="utf-8"))
    del manifest["rig"]
    (directory / "manifest.yaml").write_text(yaml.safe_dump(manifest), encoding="utf-8")
    plan = make_plan(configured(), pack=directory)
    assert plan.stage("calibration").error == "calibration (compute) isn't implemented until the target-based calibration tool, which waits for the rig (D-266)"
    assert "the recording has no rig.yaml" in plan.warnings


# --- the configuration


def test_configuration_errors():
    with pytest.raises(ConfigurationError, match="avis_pipeline"):
        parse_configuration({"source": {"pack": "x"}}, base=Path("."), name="test")
    with pytest.raises(ConfigurationError, match="unknown stage"):
        configured(meshing={})
    with pytest.raises(ConfigurationError, match="mode must be one of compute, auto"):
        configured(deskew={"mode": "provided"})
    with pytest.raises(ConfigurationError, match="unknown keys"):
        configured(trajectory={"mode": "provided", "speed": 3})
    with pytest.raises(ConfigurationError, match="grow from near to far"):
        configured(surface={"voxel": {"near": "0.1m", "middle": 0.08}})
    with pytest.raises(ConfigurationError, match="isn't a length"):
        configured(surface={"voxel": {"near": "five"}})
    with pytest.raises(ConfigurationError, match="methods"):
        configured(dynamic_removal={"methods": ["magic"]})
    with pytest.raises(ConfigurationError, match="needs pack"):
        parse_configuration({"avis_pipeline": 1, "source": {"adapter": "kitti360"}}, base=Path("."), name="test")
    with pytest.raises(ConfigurationError, match="true or false"):
        configured(appearance={"textures": "yes"})


def test_a_relative_pack_is_relative_to_the_configuration(tmp_path):
    path = tmp_path / "configurations" / "mine.yaml"
    path.parent.mkdir()
    path.write_text("avis_pipeline: 1\nsource: { pack: ../recording }\n", encoding="utf-8")
    configuration = load_configuration(path)
    assert configuration.pack == tmp_path / "configurations" / ".." / "recording"
    assert configuration.stage("trajectory") == StageConfiguration()


def test_a_pack_that_isnt_one(tmp_path):
    with pytest.raises(RecordingError, match="no manifest.yaml"):
        load_recording(tmp_path)
    directory = write_recording(tmp_path / "boxes")
    manifest = yaml.safe_load((directory / "manifest.yaml").read_text(encoding="utf-8"))
    del manifest["boxes"]
    (directory / "manifest.yaml").write_text(yaml.safe_dump(manifest), encoding="utf-8")
    with pytest.raises(RecordingError, match="boxes without a box file"):
        load_recording(directory)


# --- the stage interface


def test_every_implementation_is_registered_under_its_stage_and_mode():
    for (stage, key), cls in IMPLEMENTATIONS.items():
        assert stage in STAGES and cls.stage == stage
        assert cls.mode == Mode(key.split(":")[0])
        assert cls.method
        assert issubclass(cls, PendingStage) == (cls.comes_with is not None)
    assert not set(LATER) & set(IMPLEMENTATIONS)


def test_ready_stages_run(tmp_path):
    plan = check_plan(plan_for(load_configuration(KITTI360_PROVIDED), tmp_path))
    context = BuildContext(recording=plan.recording, plan=plan, output=tmp_path / "world")
    for name in ("time_sync", "calibration", "deskew", "textures"):
        stage = plan.stage(name).make()
        assert stage.ready
        stage.run(context)
    assert context.results["time_sync"] == {"velodyne": 0.0, "sick": 0.0, "oxts": 0.0}
    assert set(context.results["calibration"]) == {"velodyne", "sick", "oxts"}
    assert context.results["deskew"] == "instantaneous"
    with pytest.raises(NotImplementedError, match="comes with task 18.5"):
        plan.stage("trajectory").make().run(context)


# --- the command line


def test_plan_command(tmp_path, capsys):
    pack = write_recording(tmp_path / "recording")
    assert cli.main(["plan", str(KITTI360_PROVIDED), "--pack", str(pack)]) == 0
    output = capsys.readouterr().out
    assert "trajectory" in output and "The plan is valid" in output

    pack = write_recording(tmp_path / "no_labels", products=("poses", "boxes", "fused_points"))
    assert cli.main(["plan", str(KITTI360_PROVIDED), "--pack", str(pack)]) == 1
    assert "ERROR: mode provided needs labels" in capsys.readouterr().out

    assert cli.main(["plan", str(tmp_path / "missing.yaml")]) == 1


def test_build_runs_the_same_plan_and_stops_before_running_a_pending_stage(tmp_path, capsys):
    pack = write_recording(tmp_path / "recording")
    assert cli.main(["build", str(KITTI360_PROVIDED), "--pack", str(pack), "--output", str(tmp_path / "world")]) == 2
    assert "The plan is valid" in capsys.readouterr().out
    assert not (tmp_path / "world").exists()

    pack = write_recording(tmp_path / "no_poses", products=("boxes", "fused_points", "labels"))
    assert cli.main(["build", str(KITTI360_PROVIDED), "--pack", str(pack), "--output", str(tmp_path / "world")]) == 1
