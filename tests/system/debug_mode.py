"""
The debug-mode test (docs/design/02-communication.md §8.1, 05a §9, docs/tasks/21-stepper-and-milestone-1.md §21.4): a
model that freezes its Driver Host, as a breakpoint does (test_sleeps with freeze_process: every other thread of the
host suspended, heartbeats and Zenoh's included), for longer than the World's host_communication_timeout (5 s) and
Zenoh's default lease (10 s).

    debug_mode.py --bin <build>/bin --work <directory> --world-setup <file> --contact-mesh <file> --worlds-root <dir>…
                  [--freeze-s 12]

Two runs, each with its own World and host:
- debug: the host started with --debug completes the frozen step and the run, without a fault;
- normal: the same host without --debug makes the World report host_unresponsive at the frozen step, and the stepper
  ends with it.

Exit codes: 0 passed, 1 failed (with the processes' output), 77 skipped: the World refused the load with
gpu_unsupported.
"""

from argparse import ArgumentParser
from pathlib import Path
import shutil
import sys
import time

import avis_system as system

FROZEN_STEP = 5
STEPS = 10
LOCKSTEP_FAILURE_EXIT_CODE = 7


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(description="A host frozen as by a breakpoint, with and without --debug")
    parser.add_argument("--bin", type=Path, required=True, help="the build's bin directory")
    parser.add_argument("--work", type=Path, required=True, help="the test's directory, emptied first")
    parser.add_argument("--world-setup", type=Path, required=True, help="the synthetic world's setup file")
    parser.add_argument("--contact-mesh", type=Path, required=True, help="the vehicle's contact mesh")
    parser.add_argument("--worlds-root", type=Path, action="append", required=True, help="world asset roots")
    parser.add_argument("--freeze-s", type=float, default=12.0, help="how long the host is frozen")
    return parser


def run_once(settings, binaries: system.Binaries, debug: bool) -> list[str]:
    label = "debug" if debug else "normal"
    directory = settings.work / label
    directory.mkdir(parents=True)
    rig = system.Rig(binaries, directory, settings.worlds_root, host_arguments=["--debug"] if debug else [])
    host_path = system.host_setup(
        directory / "hosts" / "frozen.yaml",
        "test_sleeps",
        {"at_step": FROZEN_STEP, "duration": settings.freeze_s, "freeze_process": True},
        settings.contact_mesh,
    )
    run_path = system.scenario(directory / "frozen.avis.yaml", f"frozen host ({label})", settings.world_setup, host_path)

    try:
        rig.start(rig.world)
        rig.start(rig.host)
        start = time.monotonic()
        result = rig.run_stepper(run_path, "stepper", steps=STEPS)
        took = time.monotonic() - start
        if result.exit_code != 0 and "gpu_unsupported" in result.output:
            raise system.Skipped("the World refused the load with gpu_unsupported (no DXR 1.1)")
        # The host must have thawed before it's asked to stop
        time.sleep(max(0.0, settings.freeze_s - took + 1.0))
    finally:
        codes = rig.stop()

    world_text = rig.world.output_path.read_text(encoding="utf-8", errors="replace")
    host_text = rig.host.output_path.read_text(encoding="utf-8", errors="replace")
    problems = []
    if debug:
        if result.exit_code != 0:
            problems.append(f"the stepper ended with exit code {result.exit_code}")
        if took < settings.freeze_s:
            problems.append(f"the run took {took:.1f} s, less than the freeze")
        if "faulted" in world_text:
            problems.append("the World reports a fault")
        if "debug mode" not in host_text:
            problems.append("the host doesn't say it's in debug mode")
        summary = f"{STEPS} steps in {took:.1f} s, no fault"
    else:
        if result.exit_code != LOCKSTEP_FAILURE_EXIT_CODE:
            problems.append(
                f"the stepper ended with exit code {result.exit_code}, not {LOCKSTEP_FAILURE_EXIT_CODE}"
            )
        if f"step {FROZEN_STEP}: host-a: host_unresponsive" not in result.output:
            problems.append(f"the stepper didn't report host_unresponsive at step {FROZEN_STEP}")
        if f"step {FROZEN_STEP} faulted: host_unresponsive, host host-a" not in world_text:
            problems.append(f"the World didn't log host_unresponsive at step {FROZEN_STEP}")
        summary = f"host_unresponsive at step {FROZEN_STEP} after {took:.1f} s"
    stopped_badly = {name: code for name, code in codes.items() if name in ("world", "driver_host") and code != 0}
    if stopped_badly:
        problems.append(f"not stopped cleanly (exit codes, None when killed): {stopped_badly}")
    if problems:
        return [f"{label}: " + "; ".join(problems) + "\n" + rig.report()]
    print(f"{label}: {summary}")
    return []


def run(arguments: list[str]) -> None:
    settings = make_parser().parse_args(arguments)
    settings.bin = settings.bin.resolve()
    settings.work = settings.work.resolve()
    settings.world_setup = settings.world_setup.resolve()
    settings.contact_mesh = settings.contact_mesh.resolve()
    settings.worlds_root = [root.resolve() for root in settings.worlds_root]
    binaries = system.Binaries(settings.bin)
    binaries.check()
    if settings.work.exists():
        shutil.rmtree(settings.work)
    settings.work.mkdir(parents=True)

    failures = run_once(settings, binaries, debug=True) + run_once(settings, binaries, debug=False)
    if failures:
        raise system.SystemTestError("\n".join(failures))
    print("debug mode waits out the frozen host; without it the World gives up on it")


if __name__ == "__main__":
    system.main_wrapper(lambda: run(sys.argv[1:]))
