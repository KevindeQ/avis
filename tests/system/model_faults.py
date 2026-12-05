"""
The model fault test (docs/design/05a-driver-host.md §8, 02 §8, docs/tasks/21-stepper-and-milestone-1.md §21.4): each
fault test model through the stepper, against one World and one Driver Host that stay up throughout.

    model_faults.py --bin <build>/bin --work <directory> --world-setup <file> --contact-mesh <file> --worlds-root <dir>…

For each fault model: the stepper ends with exit code 6 and the text "step k: host-a: host_fault: <fault>", and the
World logs "step k faulted: host_fault, host host-a: <fault>", at the step the model's parameters set. The next run
loads again: after test_null_dereference, whose instance the host abandons, a second run creates a fresh instance and
reaches the fault step again. test_sleeps, sleeping 3 s in an observe, is a silent slowdown: no fault, no pause.
At the end the World and the host stop cleanly.

Exit codes: 0 passed, 1 failed (with the processes' output), 77 skipped: the World refused the load with
gpu_unsupported.
"""

from argparse import ArgumentParser
from dataclasses import dataclass, field
from pathlib import Path
import shutil
import sys
import time

import avis_system as system

FAULT_EXIT_CODE = 6


@dataclass(frozen=True)
class FaultCase:
    label: str
    model: str
    parameters: dict[str, object]
    step: int
    text: str  # in the fault message


CASES = [
    FaultCase("returns_error", "test_returns_error", {"at_step": 10}, 10, "test_returns_error: failed at step 10 in observe"),
    FaultCase("throws", "test_throws", {"at_step": 12, "phase": "advance"}, 12, "test_throws: thrown at step 12 in advance"),
    FaultCase("nan_pose", "test_nan_pose", {"at_step": 8}, 8, "the vehicle state's pose.position isn't finite"),
    FaultCase("wrong_time", "test_wrong_time", {"at_step": 9}, 9, "not at t_9"),
    FaultCase("null_dereference", "test_null_dereference", {"at_step": 11}, 11, "access violation (0xC0000005)"),
    # The same again: the abandoned instance is replaced by a fresh one at the load
    FaultCase("null_dereference_reloaded", "test_null_dereference", {"at_step": 11}, 11, "access violation (0xC0000005)"),
]


@dataclass
class Outputs:
    """
    Offsets into the World's and the host's console output, so each case looks at what it caused
    """

    world: int = 0
    host: int = 0
    failures: list[str] = field(default_factory=list)


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(description="Run every fault test model through the stepper")
    parser.add_argument("--bin", type=Path, required=True, help="the build's bin directory")
    parser.add_argument("--work", type=Path, required=True, help="the test's directory, emptied first")
    parser.add_argument("--world-setup", type=Path, required=True, help="the synthetic world's setup file")
    parser.add_argument("--contact-mesh", type=Path, required=True, help="the vehicle's contact mesh")
    parser.add_argument("--worlds-root", type=Path, action="append", required=True, help="world asset roots")
    return parser


def check_fault(rig: system.Rig, case: FaultCase, result: system.StepperResult, outputs: Outputs) -> None:
    world_text, outputs.world = system.new_output(rig.world.output_path, outputs.world)
    _, outputs.host = system.new_output(rig.host.output_path, outputs.host)
    problems = []
    if result.exit_code != FAULT_EXIT_CODE:
        problems.append(f"the stepper ended with exit code {result.exit_code}, not {FAULT_EXIT_CODE}")
    stepper_line = next(
        (line for line in result.output.splitlines() if f"step {case.step}: host-a: host_fault: " in line), None
    )
    if stepper_line is None or case.text not in stepper_line:
        problems.append(f"the stepper didn't report step {case.step}'s host_fault with '{case.text}'")
    world_line = next(
        (
            line
            for line in world_text.splitlines()
            if f"step {case.step} faulted: host_fault, host host-a: " in line
        ),
        None,
    )
    if world_line is None or case.text not in world_line:
        problems.append(f"the World didn't log step {case.step}'s host_fault with '{case.text}'")
    if problems:
        outputs.failures.append(
            f"{case.label} ({case.model}): " + "; ".join(problems) + f"\n---- {case.label}.out\n{system.tail(rig.directory / (case.label + '.out'))}"
        )
    else:
        print(f"{case.label}: {stepper_line.split('] ')[-1]}")


def check_slowdown(rig: system.Rig, world_setup: Path, contact_mesh: Path, outputs: Outputs) -> None:
    label = "sleeps"
    host_path = system.host_setup(
        rig.directory / "hosts" / f"{label}.yaml",
        "test_sleeps",
        {"at_step": 5, "duration": 3.0},
        contact_mesh,
    )
    run_path = system.scenario(rig.directory / f"{label}.avis.yaml", label, world_setup, host_path)
    start = time.monotonic()
    result = rig.run_stepper(run_path, label, steps=20)
    took = time.monotonic() - start
    world_text, outputs.world = system.new_output(rig.world.output_path, outputs.world)
    problems = []
    if result.exit_code != 0:
        problems.append(f"the stepper ended with exit code {result.exit_code}")
    if took < 3.0:
        problems.append(f"the run took {took:.1f} s, less than the model's sleep")
    if "faulted" in world_text:
        problems.append("the World reports a fault")
    if problems:
        outputs.failures.append(f"{label}: " + "; ".join(problems) + f"\n---- {label}.out\n{system.tail(rig.directory / (label + '.out'))}")
    else:
        print(f"{label}: 20 steps in {took:.1f} s, no fault")


def run(arguments: list[str]) -> None:
    settings = make_parser().parse_args(arguments)
    settings.bin = settings.bin.resolve()
    settings.work = settings.work.resolve()
    world_setup = settings.world_setup.resolve()
    contact_mesh = settings.contact_mesh.resolve()
    binaries = system.Binaries(settings.bin)
    binaries.check()
    if settings.work.exists():
        shutil.rmtree(settings.work)
    settings.work.mkdir(parents=True)

    rig = system.Rig(binaries, settings.work, [root.resolve() for root in settings.worlds_root])
    outputs = Outputs()
    try:
        rig.start(rig.world)
        rig.start(rig.host)
        for case in CASES:
            host_path = system.host_setup(
                settings.work / "hosts" / f"{case.label}.yaml", case.model, case.parameters, contact_mesh
            )
            run_path = system.scenario(settings.work / f"{case.label}.avis.yaml", case.label, world_setup, host_path)
            result = rig.run_stepper(run_path, case.label)
            if result.exit_code != 0 and "gpu_unsupported" in result.output:
                raise system.Skipped("the World refused the load with gpu_unsupported (no DXR 1.1)")
            check_fault(rig, case, result, outputs)
        check_slowdown(rig, world_setup, contact_mesh, outputs)
    finally:
        codes = rig.stop()
    stopped_badly = {name: code for name, code in codes.items() if name in ("world", "driver_host") and code != 0}
    if stopped_badly:
        outputs.failures.append(f"not stopped cleanly (exit codes, None when killed): {stopped_badly}\n{rig.report()}")
    if outputs.failures:
        raise system.SystemTestError("\n".join(outputs.failures))
    print("every fault reported at its step")


if __name__ == "__main__":
    system.main_wrapper(lambda: run(sys.argv[1:]))
