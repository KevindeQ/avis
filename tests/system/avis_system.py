"""
Running the World, a Driver Host and the stepper as processes for the system tests (docs/design/13-build-and-quality.md
§6, docs/tasks/21-stepper-and-milestone-1.md).

Each process gets its own configuration file in the test's directory: loopback endpoints on ports picked for the test,
no multicast scouting, its log file there too. A process is started, waited for until it logs that it's running, and
stopped by its stop event (Local\\<program>_stop_<pid>, apps/shared/application/stop_signal.h), as the Workbench stops
its local processes; it's killed only when that doesn't end it.

The tests run with `uv run --project tools/data-trace python tests/system/<test>.py`, so avis-hashdiff is importable.
"""

from __future__ import annotations

import ctypes
from dataclasses import dataclass, field
from pathlib import Path
import socket
import subprocess
import sys
import time

# CTest's SKIP_RETURN_CODE: the machine can't run the test (no GPU with DXR 1.1, no world)
SKIPPED = 77

RUNNING_LINE = "running; Ctrl+C stops it"
LOG_TAIL_LINES = 40


class SystemTestError(Exception):
    pass


class Skipped(Exception):
    pass


def free_ports(count: int) -> list[int]:
    """
    Ports nobody listens on now, distinct; a test's processes listen on them
    """
    sockets = []
    try:
        for _ in range(count):
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.bind(("127.0.0.1", 0))
            sockets.append(s)
        return [s.getsockname()[1] for s in sockets]
    finally:
        for s in sockets:
            s.close()


def endpoint(port: int) -> str:
    return f"tcp/127.0.0.1:{port}"


def _yaml_list(items: list[str]) -> str:
    return "[" + ", ".join(f'"{item}"' for item in items) + "]"


def _yaml_path(path: Path) -> str:
    return '"' + path.as_posix() + '"'


def _zenoh(listen: list[str], connect: list[str]) -> str:
    return (
        "zenoh:\n"
        "  mode: peer\n"
        f"  listen: {_yaml_list(listen)}\n"
        f"  connect: {_yaml_list(connect)}\n"
        "  scouting: { multicast: { enabled: false } }\n"
    )


def world_configuration(
    directory: Path,
    world_id: str,
    worlds_roots: list[Path],
    listen: list[str],
    connect: list[str],
    datasets_roots: list[Path] | None = None,
) -> Path:
    path = directory / "world.yaml"
    roots = "[" + ", ".join(_yaml_path(root) for root in worlds_roots) + "]"
    datasets = "[" + ", ".join(_yaml_path(root) for root in datasets_roots or []) + "]"
    path.write_text(
        f"world_id: {world_id}\n"
        f"worlds: {{ roots: {roots} }}\n"
        f"datasets: {{ roots: {datasets} }}\n"
        + _zenoh(listen, connect)
        + "logging: { level: info, file: world.log, console: true }\n",
        encoding="utf-8",
    )
    return path


def driver_host_configuration(
    directory: Path, host_id: str, listen: list[str], connect: list[str], observe_delay_ms: int = 0
) -> Path:
    path = directory / "driver_host.yaml"
    testing = f"testing: {{ observe_delay: {observe_delay_ms}ms }}\n" if observe_delay_ms > 0 else ""
    path.write_text(
        f"host_id: {host_id}\n"
        + _zenoh(listen, connect)
        + "logging: { level: info, file: driver_host.log, console: true }\n"
        + "tile_cache: { path: tiles }\n"
        + testing,
        encoding="utf-8",
    )
    return path


def stepper_configuration(directory: Path, connect: list[str]) -> Path:
    path = directory / "stepper.yaml"
    path.write_text(
        _zenoh([], connect)
        + "logging: { level: info, file: stepper.log, console: true }\n"
        + "lockstep: { communication_timeout: 10s, bind_timeout: 30s, unload_timeout: 10s }\n",
        encoding="utf-8",
    )
    return path


def tail(path: Path, lines: int = LOG_TAIL_LINES) -> str:
    if not path.exists():
        return f"({path.name} wasn't written)"
    text = path.read_text(encoding="utf-8", errors="replace").splitlines()
    return "\n".join(text[-lines:])


def _set_stop_event(program: str, pid: int) -> bool:
    """
    Sets Local\\<program>_stop_<pid>, which ends a headless application as Ctrl+C does; False when there's no such event
    """
    event_modify_state = 0x0002
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenEventW.restype = ctypes.c_void_p
    kernel32.OpenEventW.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_wchar_p]
    kernel32.SetEvent.argtypes = [ctypes.c_void_p]
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel32.OpenEventW(event_modify_state, False, f"Local\\{program}_stop_{pid}")
    if not handle:
        return False
    try:
        return bool(kernel32.SetEvent(handle))
    finally:
        kernel32.CloseHandle(handle)


_job_handle = None


def _kill_with_this_process(popen: subprocess.Popen) -> None:
    """
    Puts the process in a job that ends with this one, so a test killed by its timeout leaves no World or host behind
    """
    global _job_handle
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateJobObjectW.restype = ctypes.c_void_p
    kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
    kernel32.SetInformationJobObject.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32]
    kernel32.AssignProcessToJobObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    if _job_handle is None:
        job = kernel32.CreateJobObjectW(None, None)
        if not job:
            return

        class BasicLimits(ctypes.Structure):
            _fields_ = [
                ("PerProcessUserTimeLimit", ctypes.c_int64),
                ("PerJobUserTimeLimit", ctypes.c_int64),
                ("LimitFlags", ctypes.c_uint32),
                ("MinimumWorkingSetSize", ctypes.c_size_t),
                ("MaximumWorkingSetSize", ctypes.c_size_t),
                ("ActiveProcessLimit", ctypes.c_uint32),
                ("Affinity", ctypes.c_size_t),
                ("PriorityClass", ctypes.c_uint32),
                ("SchedulingClass", ctypes.c_uint32),
            ]

        class IoCounters(ctypes.Structure):
            _fields_ = [(name, ctypes.c_uint64) for name in ("r", "w", "o", "rb", "wb", "ob")]

        class ExtendedLimits(ctypes.Structure):
            _fields_ = [
                ("BasicLimitInformation", BasicLimits),
                ("IoInfo", IoCounters),
                ("ProcessMemoryLimit", ctypes.c_size_t),
                ("JobMemoryLimit", ctypes.c_size_t),
                ("PeakProcessMemoryUsed", ctypes.c_size_t),
                ("PeakJobMemoryUsed", ctypes.c_size_t),
            ]

        job_object_extended_limit_information = 9
        job_object_limit_kill_on_job_close = 0x2000
        limits = ExtendedLimits()
        limits.BasicLimitInformation.LimitFlags = job_object_limit_kill_on_job_close
        kernel32.SetInformationJobObject(
            job, job_object_extended_limit_information, ctypes.byref(limits), ctypes.sizeof(limits)
        )
        _job_handle = job  # never closed: it closes when this process ends, killing what's in it
    kernel32.AssignProcessToJobObject(_job_handle, ctypes.c_void_p(int(popen._handle)))


@dataclass
class Process:
    """
    One of the test's World or Driver Host processes; its console output goes to <name>.out in its directory
    """

    name: str  # world, driver_host
    program: str  # avis_world, avis_driver_host
    executable: Path
    arguments: list[str]
    directory: Path
    popen: subprocess.Popen | None = None
    _output: object = field(default=None, repr=False)

    @property
    def output_path(self) -> Path:
        return self.directory / f"{self.name}.out"

    @property
    def log_path(self) -> Path:
        return self.directory / f"{self.name}.log"

    def start(self) -> None:
        self._output = open(self.output_path, "w", encoding="utf-8")
        self.popen = subprocess.Popen(
            [str(self.executable), *self.arguments],
            cwd=self.directory,
            stdout=self._output,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
        )
        _kill_with_this_process(self.popen)

    def wait_running(self, timeout_s: float = 60.0) -> None:
        """
        Until the process logs that it's running (it's discoverable then); SystemTestError when it ends first
        """
        assert self.popen is not None
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            if self.output_path.exists() and RUNNING_LINE in self.output_path.read_text(
                encoding="utf-8", errors="replace"
            ):
                return
            if self.popen.poll() is not None:
                raise SystemTestError(
                    f"{self.name} ended with exit code {self.popen.returncode} before running:\n{tail(self.output_path)}"
                )
            time.sleep(0.1)
        raise SystemTestError(f"{self.name} didn't run within {timeout_s:.0f} s:\n{tail(self.output_path)}")

    def stop(self, timeout_s: float = 30.0) -> int | None:
        """
        Asks the process to stop, kills it when it doesn't; its exit code, None when it had to be killed
        """
        if self.popen is None:
            return None
        try:
            if self.popen.poll() is None:
                if _set_stop_event(self.program, self.popen.pid):
                    try:
                        return self.popen.wait(timeout_s)
                    except subprocess.TimeoutExpired:
                        pass
                self.popen.kill()
                self.popen.wait()
                return None
            return self.popen.returncode
        finally:
            if self._output is not None:
                self._output.close()
                self._output = None


@dataclass(frozen=True)
class Binaries:
    """
    The build's bin directory: <bin>/world/avis_world.exe, <bin>/driver_host/avis_driver_host.exe,
    <bin>/stepper/avis_stepper.exe
    """

    root: Path

    @property
    def world(self) -> Path:
        return self.root / "world" / "avis_world.exe"

    @property
    def driver_host(self) -> Path:
        return self.root / "driver_host" / "avis_driver_host.exe"

    @property
    def stepper(self) -> Path:
        return self.root / "stepper" / "avis_stepper.exe"

    def check(self) -> None:
        for executable in (self.world, self.driver_host, self.stepper):
            if not executable.is_file():
                raise SystemTestError(f"{executable} isn't built")


@dataclass(frozen=True)
class StepperResult:
    exit_code: int
    output: str


def run_stepper(
    binaries: Binaries, directory: Path, arguments: list[str], timeout_s: float = 900.0
) -> StepperResult:
    """
    The stepper in `directory`, its console output in stepper.out there
    """
    output_path = directory / "stepper.out"
    with open(output_path, "w", encoding="utf-8") as output:
        try:
            completed = subprocess.run(
                [str(binaries.stepper), *arguments],
                cwd=directory,
                stdout=output,
                stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL,
                timeout=timeout_s,
            )
            code = completed.returncode
        except subprocess.TimeoutExpired:
            code = -1
    return StepperResult(code, output_path.read_text(encoding="utf-8", errors="replace"))


def processes_report(directory: Path, names: list[str]) -> str:
    """
    The tails of the processes' console output, for a failure
    """
    parts = []
    for name in names:
        parts.append(f"---- {name} ({directory / (name + '.out')})\n{tail(directory / (name + '.out'))}")
    return "\n".join(parts)


def main_wrapper(run) -> None:
    """
    Runs a test's main: exit 0 when it passes, 1 when it fails, SKIPPED when the machine can't run it
    """
    try:
        run()
    except Skipped as skipped:
        print(f"skipped: {skipped}")
        sys.exit(SKIPPED)
    except SystemTestError as error:
        print(f"FAILED: {error}")
        sys.exit(1)
    sys.exit(0)
