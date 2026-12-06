"""
The lost-process tests (docs/design/02-communication.md §8, A-16, docs/tasks/21-stepper-and-milestone-1.md §21.4): the
World or the Driver Host killed in the middle of a run, as a crash ends it.

    lost_process.py --lost world|host --bin <build>/bin --work <directory> --scenario <run file> --worlds-root <dir>…
                    [--kill-at-step 100] [--observe-delay-ms 20]

The run is slowed by the host's observe delay (driver_host.yaml's testing.observe_delay), so it's still going at
--kill-at-step, which the stepper's hash file tells (each committed step is flushed). Then:
- world: the stepper ends with world_lost (the World disconnected) and exit code 6, and the host unloads its run;
- host: the World reports host_lost for the step in flight, and the stepper pauses on it and ends with exit code 6.
Either way the run can't go on: the killed process is started again and a new run (a new load from step 0) completes
its first steps (A-16).

Exit codes: 0 passed, 1 failed (with the processes' output), 77 skipped: the World refused the load with
gpu_unsupported.
"""

from argparse import ArgumentParser
from pathlib import Path
import shutil
import sys
import time

import avis_system as system

FAULT_EXIT_CODE = 6
STEPS_AFTER_RESTART = 50


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(description="Kill the World or the host in the middle of a run")
    parser.add_argument("--lost", choices=["world", "host"], required=True, help="the process killed")
    parser.add_argument("--bin", type=Path, required=True, help="the build's bin directory")
    parser.add_argument("--work", type=Path, required=True, help="the test's directory, emptied first")
    parser.add_argument("--scenario", type=Path, required=True, help="the run file")
    parser.add_argument("--worlds-root", type=Path, action="append", required=True, help="world asset roots")
    parser.add_argument("--kill-at-step", type=int, default=100, help="the step after which the process is killed")
    parser.add_argument("--observe-delay-ms", type=int, default=20, help="the host's sleep before each observe")
    return parser


def wait_for_step(stepper: system.Process, hashes: Path, step: int, timeout_s: float = 120.0) -> None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        last = system.last_step(hashes)
        if last is not None and last >= step:
            return
        if stepper.popen is not None and stepper.popen.poll() is not None:
            raise system.SystemTestError(
                f"the stepper ended with exit code {stepper.popen.returncode} before step {step}"
            )
        time.sleep(0.05)
    raise system.SystemTestError(f"the run didn't reach step {step} within {timeout_s:.0f} s")


def run(arguments: list[str]) -> None:
    settings = make_parser().parse_args(arguments)
    settings.bin = settings.bin.resolve()
    settings.work = settings.work.resolve()
    scenario = settings.scenario.resolve()
    binaries = system.Binaries(settings.bin)
    binaries.check()
    if settings.work.exists():
        shutil.rmtree(settings.work)
    settings.work.mkdir(parents=True)

    rig = system.Rig(
        binaries,
        settings.work,
        [root.resolve() for root in settings.worlds_root],
        observe_delay_ms=settings.observe_delay_ms,
    )
    hashes = settings.work / "stepper.hashes"
    problems = []
    try:
        rig.start(rig.world)
        rig.start(rig.host)
        stepper = rig.start_stepper(scenario, "stepper", hashes.name)
        try:
            wait_for_step(stepper, hashes, settings.kill_at_step)
        except system.SystemTestError:
            output = stepper.output_path.read_text(encoding="utf-8", errors="replace")
            if "gpu_unsupported" in output:
                raise system.Skipped("the World refused the load with gpu_unsupported (no DXR 1.1)")
            raise
        world_offset = len(rig.world.output_path.read_text(encoding="utf-8", errors="replace"))
        host_offset = len(rig.host.output_path.read_text(encoding="utf-8", errors="replace"))
        lost = rig.world if settings.lost == "world" else rig.host
        lost.kill()
        killed_after = system.last_step(hashes)
        code = stepper.wait(60.0)
        output = stepper.output_path.read_text(encoding="utf-8", errors="replace")
        if code != FAULT_EXIT_CODE:
            problems.append(f"the stepper ended with exit code {code}, not {FAULT_EXIT_CODE}")
        if settings.lost == "world":
            if "world_lost" not in output:
                problems.append("the stepper didn't report world_lost")
            # The host notices the World's token go, or the stepper's unload, after the failed step, comes first
            deadline = time.monotonic() + 30.0
            host_text = ""
            while time.monotonic() < deadline:
                host_text, _ = system.new_output(rig.host.output_path, host_offset)
                if any(line in host_text for line in ("the World is gone: unloading the run", "unloading the run, as asked")):
                    break
                time.sleep(0.1)
            else:
                problems.append("the host didn't unload its run")
        else:
            if "host_lost" not in output:
                problems.append("the stepper didn't report host_lost")
            world_text, _ = system.new_output(rig.world.output_path, world_offset)
            if "faulted: host_lost, host host-a" not in world_text:
                problems.append("the World didn't report host_lost")
        print(f"killed the {settings.lost} after step {killed_after}; stepper: exit code {code}")
        failure_lines = [line for line in output.splitlines() if "_lost" in line]
        if failure_lines:
            print(f"  {failure_lines[-1].split('] ')[-1]}")

        # A restart needs a new load (A-16): the run starts again at step 0
        restarted = rig.make_world("world_restarted", restarted=True) if settings.lost == "world" else rig.make_host("driver_host_restarted")
        rig.start(restarted)
        result = rig.run_stepper(scenario, "stepper_restarted", steps=STEPS_AFTER_RESTART)
        if result.exit_code != 0:
            problems.append(f"after the restart, the stepper ended with exit code {result.exit_code}")
        else:
            print(f"restarted the {settings.lost}: a new run completed {STEPS_AFTER_RESTART} steps")
    finally:
        codes = rig.stop()
    killed = "world" if settings.lost == "world" else "driver_host"
    stopped_badly = {
        name: code
        for name, code in codes.items()
        if name in ("world", "driver_host", "world_restarted", "driver_host_restarted") and name != killed and code != 0
    }
    if stopped_badly:
        problems.append(f"not stopped cleanly (exit codes, None when killed): {stopped_badly}")
    if problems:
        raise system.SystemTestError("; ".join(problems) + "\n" + rig.report())
    print(f"the {settings.lost}'s loss ended the run, and a restart with a new load ran")


if __name__ == "__main__":
    system.main_wrapper(lambda: run(sys.argv[1:]))
