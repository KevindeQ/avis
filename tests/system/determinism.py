"""
The determinism tests (docs/design/03-simulation-core.md §6, 13 §6, docs/tasks/21-stepper-and-milestone-1.md §21.3):
the same run several times with a World, a Driver Host and the stepper as processes, each recording its hashes
(--record-hashes), compared per process with avis-hashdiff. Every process's file must be identical, samples included:
the runs are on the same GPU and driver.

    determinism.py --bin <build>/bin --work <directory> --scenario <run file> --worlds-root <directory>…
                   [--world-id <id>] [--variant] [--observe-delay-ms N] [--shared-memory] [--steps N]

Runs, each in its own directory under --work (emptied first):
- first, second: the World started first, then the host, then the stepper;
- with --variant, reordered: the host started first, then the World, and the host sleeps --observe-delay-ms before each
  observe (driver_host.yaml's testing.observe_delay, a test build's), so arrival order and timing differ;
- with --shared-memory, shared_memory: every process with zenoh.shared_memory.enabled (02 §2.1, D-235), so the World's
  sensor samples reach the host and the stepper (the Workbench's side) in shared memory. Each process must log that
  shared memory carried them: the World buffers taken from its pool, the host and the stepper samples received.
Each later run is compared with the first.

Exit codes: 0 identical, 1 a difference or a failed run (with the processes' output), 77 skipped: the World refused the
load with gpu_unsupported, or --world-id is in none of the roots.
"""

from argparse import ArgumentParser
from dataclasses import dataclass
from pathlib import Path
import re
import shutil
import sys

import avis_system as system
from data_trace.hashdiff import main as hashdiff
from data_trace.hashdiff.hash_file import read_hash_file

WORLD_PROCESS_ID = "world-system"
HOST_PROCESS_ID = "host-a"
HASH_FILES = ("world.hashes", "driver_host.hashes", "stepper.hashes")


@dataclass(frozen=True)
class RunPlan:
    label: str
    host_first: bool
    observe_delay_ms: int
    shared_memory: bool = False


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(description="Run a scenario several times and compare every process's hashes")
    parser.add_argument("--bin", type=Path, required=True, help="the build's bin directory")
    parser.add_argument("--work", type=Path, required=True, help="the test's directory, emptied first")
    parser.add_argument("--scenario", type=Path, required=True, help="the run file")
    parser.add_argument("--worlds-root", type=Path, action="append", required=True, help="world asset roots")
    parser.add_argument("--world-id", help="the world the run needs; the test is skipped when no root has it")
    parser.add_argument("--variant", action="store_true", help="also a run in the other order with a slow host")
    parser.add_argument("--observe-delay-ms", type=int, default=20, help="the slow host's sleep before observe")
    parser.add_argument("--shared-memory", action="store_true", help="also a run with shared memory on World and host")
    parser.add_argument("--steps", type=int, help="stop after this many steps instead of at the end of data")
    return parser


def run_once(settings, binaries: system.Binaries, plan: RunPlan) -> Path:
    directory = settings.work / plan.label
    directory.mkdir(parents=True)
    world_port, host_port = system.free_ports(2)
    world_endpoint = system.endpoint(world_port)
    host_endpoint = system.endpoint(host_port)

    # The process started second connects to the first; the stepper connects to both
    system.world_configuration(
        directory,
        WORLD_PROCESS_ID,
        settings.worlds_root,
        listen=[world_endpoint],
        connect=[host_endpoint] if plan.host_first else [],
        shared_memory=plan.shared_memory,
    )
    system.driver_host_configuration(
        directory,
        HOST_PROCESS_ID,
        listen=[host_endpoint],
        connect=[] if plan.host_first else [world_endpoint],
        observe_delay_ms=plan.observe_delay_ms,
        shared_memory=plan.shared_memory,
    )
    system.stepper_configuration(directory, connect=[world_endpoint, host_endpoint], shared_memory=plan.shared_memory)

    world = system.Process(
        "world",
        "avis_world",
        binaries.world,
        ["--configuration", "world.yaml", "--record-hashes", "world.hashes"],
        directory,
    )
    host = system.Process(
        "driver_host",
        "avis_driver_host",
        binaries.driver_host,
        ["--configuration", "driver_host.yaml", "--record-hashes", "driver_host.hashes"],
        directory,
    )
    order = [host, world] if plan.host_first else [world, host]
    arguments = [
        "--configuration",
        "stepper.yaml",
        "--scenario",
        str(settings.scenario),
        "--world",
        WORLD_PROCESS_ID,
        "--host",
        f"{HOST_PROCESS_ID}={HOST_PROCESS_ID}",
        "--record-hashes",
        "stepper.hashes",
    ]
    if settings.steps is not None:
        arguments += ["--steps", str(settings.steps)]

    stops: dict[str, int | None] = {}
    try:
        for process in order:
            process.start()
            process.wait_running()
        result = system.run_stepper(binaries, directory, arguments)
    finally:
        for process in order:
            stops[process.name] = process.stop()

    if result.exit_code != 0:
        if "gpu_unsupported" in result.output:
            raise system.Skipped("the World refused the load with gpu_unsupported (no DXR 1.1)")
        raise system.SystemTestError(
            f"run '{plan.label}': the stepper ended with exit code {result.exit_code}\n"
            + system.processes_report(directory, ["stepper", "world", "driver_host"])
        )
    stopped_badly = {name: code for name, code in stops.items() if code != 0}
    if stopped_badly:
        raise system.SystemTestError(
            f"run '{plan.label}': not stopped cleanly (exit codes, None when killed): {stopped_badly}\n"
            + system.processes_report(directory, ["world", "driver_host"])
        )
    for name in HASH_FILES:
        if not (directory / name).is_file():
            raise system.SystemTestError(f"run '{plan.label}': {name} wasn't written")
    if plan.shared_memory:
        check_shared_memory(plan, directory)
    summary = [line for line in result.output.splitlines() if "stepper: stopped after" in line]
    print(f"run '{plan.label}': {summary[-1].split('] ')[-1] if summary else 'done'}")
    return directory


SHARED_MEMORY_LINE = re.compile(
    r"shared memory: (\d+) buffer\(s\) taken from the pool, (\d+) on the heap \(the pool was full\), "
    r"(\d+) sample\(s\) received in shared memory"
)


def check_shared_memory(plan: RunPlan, directory: Path) -> None:
    """
    The World and the host log what shared memory carried when their sessions close (network::session::close): the
    World must have taken its samples' buffers from its pool, and the host and the stepper received them in shared memory
    """
    counts = {}
    for name in ("world", "driver_host", "stepper"):
        output = (directory / f"{name}.out").read_text(encoding="utf-8", errors="replace")
        found = SHARED_MEMORY_LINE.findall(output)
        if not found:
            raise system.SystemTestError(
                f"run '{plan.label}': {name} didn't log what shared memory carried\n"
                + system.processes_report(directory, [name])
            )
        counts[name] = tuple(int(value) for value in found[-1])
    world_allocated, world_fell_back, _ = counts["world"]
    _, _, host_received = counts["driver_host"]
    _, _, stepper_received = counts["stepper"]
    print(
        f"run '{plan.label}': the World took {world_allocated} buffer(s) from its pool ({world_fell_back} on the heap); "
        f"received in shared memory: {host_received} by the host, {stepper_received} by the stepper"
    )
    if world_allocated == 0 or host_received == 0 or stepper_received == 0:
        raise system.SystemTestError(f"run '{plan.label}': shared memory wasn't used")


def gpu_line(directory: Path) -> str:
    output = (directory / "world.out").read_text(encoding="utf-8", errors="replace")
    for line in output.splitlines():
        if "] GPU: " in line:
            return line.split("] GPU: ", 1)[1]
    return "(no GPU line in world.out)"


def final_hashes(directory: Path) -> list[str]:
    """
    Each process's last line: the reference hashes of D-301
    """
    lines = []
    for name in HASH_FILES:
        file = read_hash_file(directory / name)
        last = file.lines[-1] if file.lines else None
        if last is None:
            lines.append(f"  {file.process}: no lines")
        else:
            lines.append(
                f"  {file.process}: {len(file.lines)} lines, last: run {last.run}, step {last.step}, "
                f"{last.kind} '{last.name}' {last.hash}"
            )
    return lines


def run(arguments: list[str]) -> None:
    settings = make_parser().parse_args(arguments)
    # The processes run in their own directories
    settings.bin = settings.bin.resolve()
    settings.work = settings.work.resolve()
    settings.scenario = settings.scenario.resolve()
    settings.worlds_root = [root.resolve() for root in settings.worlds_root]
    binaries = system.Binaries(settings.bin)
    binaries.check()
    if not settings.scenario.is_file():
        raise system.SystemTestError(f"{settings.scenario} doesn't exist")
    if settings.world_id is not None and not any(
        (root / settings.world_id).is_dir() for root in settings.worlds_root
    ):
        roots = ", ".join(str(root) for root in settings.worlds_root)
        raise system.Skipped(f"the world '{settings.world_id}' isn't in {roots}")

    if settings.work.exists():
        shutil.rmtree(settings.work)
    settings.work.mkdir(parents=True)

    plans = [RunPlan("first", False, 0), RunPlan("second", False, 0)]
    if settings.variant:
        plans.append(RunPlan("reordered", True, settings.observe_delay_ms))
    if settings.shared_memory:
        plans.append(RunPlan("shared_memory", False, 0, shared_memory=True))
    directories = [run_once(settings, binaries, plan) for plan in plans]

    print(f"GPU: {gpu_line(directories[0])}")
    print("final hashes:")
    for line in final_hashes(directories[0]):
        print(line)

    different = []
    for plan, directory in zip(plans[1:], directories[1:]):
        print(f"---- avis-hashdiff {plans[0].label} {plan.label}")
        sys.stdout.flush()
        if hashdiff.run([str(directories[0]), str(directory)]) != hashdiff.EXIT_IDENTICAL:
            different.append(plan.label)
        sys.stdout.flush()
    if different:
        raise system.SystemTestError(f"runs differ from '{plans[0].label}': {', '.join(different)}")
    print("every process identical")


if __name__ == "__main__":
    system.main_wrapper(lambda: run(sys.argv[1:]))
