"""
The performance baseline (docs/tasks/21-stepper-and-milestone-1.md §21.5, D-301): a run with the World, a Driver Host and
the stepper at `max` speed, the stepper recording each committed step's timings (--record-timings), summarized.

    performance.py --bin <build>/bin --work <directory> --scenario <run file> --worlds-root <directory>…
                   [--world-id <id>] [--shared-memory on|off|both] [--steps N]

Each run (shared_memory_on, shared_memory_off) has its own directory under --work (emptied first), with every process's
configuration, output and log, the stepper's timings.csv and the summary, performance.txt, which is also printed:
- the steps committed, the stepping time and the steps per second (the stepper's own line);
- for the World and each host, every phase (02 §5.7's timings) over the steps after step 0: mean, median, p95, max;
- the stepper's time per step (send to commit), and the scene stream's and the observed samples' bytes per step.
Step 0 (the load's first step, with its wiring and tile loads) is given on its own.

It measures, it doesn't judge: no target is set for the step rate. Exit codes: 0 measured, 1 a failed run (with the
processes' output), 77 skipped: the World refused the load with gpu_unsupported, or --world-id is in none of the roots.
"""

from argparse import ArgumentParser
from collections import defaultdict
import csv
from pathlib import Path
import re
import shutil
import statistics
import sys

import avis_system as system

WORLD_PROCESS_ID = "world-system"
HOST_PROCESS_ID = "host-a"
STOPPED_LINE = re.compile(r"stepper: stopped after (\d+) committed step\(s\): .*; stepping took ([\d.]+) s \(([\d.]+) steps/s\)")


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(description="Run a scenario at max speed and summarize its per-step timings")
    parser.add_argument("--bin", type=Path, required=True, help="the build's bin directory")
    parser.add_argument("--work", type=Path, required=True, help="the test's directory, emptied first")
    parser.add_argument("--scenario", type=Path, required=True, help="the run file")
    parser.add_argument("--worlds-root", type=Path, action="append", required=True, help="world asset roots")
    parser.add_argument("--world-id", help="the world the run needs; the test is skipped when no root has it")
    parser.add_argument(
        "--shared-memory", choices=["on", "off", "both"], default="both", help="zenoh.shared_memory.enabled everywhere"
    )
    parser.add_argument("--steps", type=int, help="stop after this many steps instead of at the end of data")
    return parser


def run_once(settings, binaries: system.Binaries, label: str, shared_memory: bool) -> Path:
    directory = settings.work / label
    directory.mkdir(parents=True)
    world_port, host_port = system.free_ports(2)
    world_endpoint = system.endpoint(world_port)
    host_endpoint = system.endpoint(host_port)
    system.world_configuration(
        directory, WORLD_PROCESS_ID, settings.worlds_root, listen=[world_endpoint], connect=[], shared_memory=shared_memory
    )
    system.driver_host_configuration(
        directory, HOST_PROCESS_ID, listen=[host_endpoint], connect=[world_endpoint], shared_memory=shared_memory
    )
    system.stepper_configuration(directory, connect=[world_endpoint, host_endpoint], shared_memory=shared_memory)
    world = system.Process("world", "avis_world", binaries.world, ["--configuration", "world.yaml"], directory)
    host = system.Process(
        "driver_host", "avis_driver_host", binaries.driver_host, ["--configuration", "driver_host.yaml"], directory
    )
    arguments = [
        "--configuration",
        "stepper.yaml",
        "--scenario",
        str(settings.scenario),
        "--world",
        WORLD_PROCESS_ID,
        "--host",
        f"{HOST_PROCESS_ID}={HOST_PROCESS_ID}",
        "--record-timings",
        "timings.csv",
    ]
    if settings.steps is not None:
        arguments += ["--steps", str(settings.steps)]

    stops: dict[str, int | None] = {}
    try:
        for process in (world, host):
            process.start()
            process.wait_running()
        result = system.run_stepper(binaries, directory, arguments, timeout_s=1700.0)
    finally:
        for process in (world, host):
            stops[process.name] = process.stop()
    if result.exit_code != 0:
        if "gpu_unsupported" in result.output:
            raise system.Skipped("the World refused the load with gpu_unsupported (no DXR 1.1)")
        raise system.SystemTestError(
            f"run '{label}': the stepper ended with exit code {result.exit_code}\n"
            + system.processes_report(directory, ["stepper", "world", "driver_host"])
        )
    stopped_badly = {name: code for name, code in stops.items() if code != 0}
    if stopped_badly:
        raise system.SystemTestError(
            f"run '{label}': not stopped cleanly (exit codes, None when killed): {stopped_badly}\n"
            + system.processes_report(directory, ["world", "driver_host"])
        )
    return directory


def percentile(values: list[float], fraction: float) -> float:
    ordered = sorted(values)
    index = min(len(ordered) - 1, max(0, round(fraction * (len(ordered) - 1))))
    return ordered[index]


def summarize(label: str, directory: Path) -> str:
    stepper_output = (directory / "stepper.out").read_text(encoding="utf-8", errors="replace")
    stopped = STOPPED_LINE.findall(stepper_output)
    world_output = (directory / "world.out").read_text(encoding="utf-8", errors="replace")
    gpu = next((line.split("] GPU: ", 1)[1] for line in world_output.splitlines() if "] GPU: " in line), "(no GPU line)")

    # (process, item) → {step: value}
    values: dict[tuple[str, str], dict[int, int]] = defaultdict(dict)
    with open(directory / "timings.csv", newline="", encoding="utf-8") as file:
        for row in csv.DictReader(file):
            key = (row["process"], row["item"])
            step = int(row["step"])
            # A phase may come twice in a step (a host's advance and observe each time); they add up
            values[key][step] = values[key].get(step, 0) + int(row["value"])
    steps = sorted({step for by_step in values.values() for step in by_step})

    lines = [f"run '{label}'", f"  GPU: {gpu}"]
    if stopped:
        committed, seconds, rate = stopped[-1]
        lines.append(f"  {committed} steps committed in {float(seconds):.2f} s: {float(rate):.1f} steps/s")
    lines.append(f"  over steps 1-{steps[-1] if steps else 0} (step 0 apart): mean / median / p95 / max")

    def table(title: str, keys: list[tuple[str, str]], unit: str, scale: float) -> None:
        if not keys:
            return
        lines.append(f"  {title}")
        width = max(len(item) for _, item in keys)
        for key in keys:
            by_step = values[key]
            later = [value / scale for step, value in by_step.items() if step > 0]
            if not later:
                continue
            first = by_step.get(0)
            lines.append(
                f"    {key[1]:<{width}}  {statistics.fmean(later):10.3f} {statistics.median(later):10.3f} "
                f"{percentile(later, 0.95):10.3f} {max(later):10.3f} {unit}"
                + (f"   step 0: {first / scale:.3f} {unit}" if first is not None else "")
            )

    processes = []
    for process, _ in values:
        if process not in processes:
            processes.append(process)
    for process in processes:
        phases = [key for key in values if key[0] == process and key[1].endswith("_us")]
        if process == "stepper":
            table("stepper: time per step (request to commit)", phases, "ms", 1000.0)
            stream_bytes = [key for key in values if key[0] == process and key[1].startswith("stream_bytes.")]
            table("stepper: scene stream bytes per step", stream_bytes, "KiB", 1024.0)
            messages = [key for key in values if key[0] == process and key[1].startswith("stream_messages.")]
            table("stepper: scene stream messages per step", messages, "", 1.0)
            samples = [key for key in values if key[0] == process and key[1].startswith("sample_bytes.")]
            table("stepper: observed sample bytes per step (steps with a sample)", samples, "KiB", 1024.0)
        else:
            name = "World" if process == "world" else f"host {process}"
            table(f"{name}: phases", phases, "ms", 1000.0)
    return "\n".join(lines)


def run(arguments: list[str]) -> None:
    settings = make_parser().parse_args(arguments)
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

    modes = {"on": [True], "off": [False], "both": [True, False]}[settings.shared_memory]
    for shared_memory in modes:
        label = "shared_memory_on" if shared_memory else "shared_memory_off"
        directory = run_once(settings, binaries, label, shared_memory)
        summary = summarize(label, directory)
        (directory / "performance.txt").write_text(summary + "\n", encoding="utf-8")
        print(summary)
        sys.stdout.flush()


if __name__ == "__main__":
    system.main_wrapper(lambda: run(sys.argv[1:]))
