"""
Comparing two runs' --record-hashes files per process (design doc 03 §6, 13 §6).

A run is a hash file, or a directory of them (one per process: the World, each Driver Host, the stepper), paired with
the other run's by file name. Two files are compared line by line: the first line where they differ is the first step
and item where the runs diverged. Timings are never in the files (A-94), so identical runs have identical files.

Sample hashes (cameras, lidars, every sensor sample) are comparable only on the same GPU and driver (D-261, D-262):
by default they're compared and a mismatch says so; SampleMode.IGNORE leaves them out of both files.
"""

from dataclasses import dataclass
from enum import Enum
from pathlib import Path

from data_trace.exceptions import HashFileError
from data_trace.hashdiff.hash_file import HashFile, HashLine, read_hash_file, read_header

SAMPLE = "sample"

_KIND_LABELS = {"reply": "reply", "stream": "stream message", "sample": "sample", "request": "request"}

SAMPLE_NOTE = (
    "A sample hash differs: camera and lidar samples are comparable only on the same GPU and driver "
    "(--camera-and-lidar ignore leaves samples out)."
)


class SampleMode(Enum):
    COMPARE = "compare"
    IGNORE = "ignore"


class DifferenceKind(Enum):
    HASH = "hash"  # the same item, another hash
    ITEM = "item"  # another item at the same place
    A_ENDS = "a_ends"  # run a has no more lines
    B_ENDS = "b_ends"  # run b has no more lines


@dataclass(frozen=True)
class Difference:
    kind: DifferenceKind
    a: HashLine | None
    b: HashLine | None

    def first(self) -> HashLine:
        """
        The line of either run where they diverge
        """
        line = self.a if self.a is not None else self.b
        assert line is not None
        return line

    def is_sample(self) -> bool:
        return any(line is not None and line.kind == SAMPLE for line in (self.a, self.b))


@dataclass(frozen=True)
class ProcessComparison:
    label: str  # the process, and the file name for a directory
    a: HashFile | None  # None: the file is only in run b
    b: HashFile | None
    difference: Difference | None
    compared: int = 0  # run a's lines that were compared
    samples_ignored: bool = False

    def identical(self) -> bool:
        return self.a is not None and self.b is not None and self.difference is None


def _kept(lines: list[HashLine], samples: SampleMode) -> list[HashLine]:
    if samples == SampleMode.COMPARE:
        return lines
    return [line for line in lines if line.kind != SAMPLE]


def first_difference(a: list[HashLine], b: list[HashLine]) -> Difference | None:
    for line_a, line_b in zip(a, b):
        if line_a.item() != line_b.item():
            return Difference(DifferenceKind.ITEM, line_a, line_b)
        if line_a.hash != line_b.hash:
            return Difference(DifferenceKind.HASH, line_a, line_b)
    if len(a) < len(b):
        return Difference(DifferenceKind.A_ENDS, None, b[len(a)])
    if len(b) < len(a):
        return Difference(DifferenceKind.B_ENDS, a[len(b)], None)
    return None


def compare_files(label: str, a: HashFile, b: HashFile, samples: SampleMode) -> ProcessComparison:
    if a.process != b.process:
        raise HashFileError(f"{a.path} is the {a.process}'s hash file and {b.path} the {b.process}'s")
    lines_a = _kept(a.lines, samples)
    lines_b = _kept(b.lines, samples)
    return ProcessComparison(
        label, a, b, first_difference(lines_a, lines_b), len(lines_a), samples == SampleMode.IGNORE
    )


def _hash_files(directory: Path) -> dict[str, Path]:
    files = {
        path.name: path
        for path in sorted(directory.iterdir())
        if path.is_file() and read_header(path) is not None
    }
    if not files:
        raise HashFileError(f"{directory}: no --record-hashes files in it")
    return files


def compare_runs(run_a: Path, run_b: Path, samples: SampleMode = SampleMode.COMPARE) -> list[ProcessComparison]:
    """
    Two hash files, or two directories of them paired by file name (a file in one run only is reported as missing)
    """
    for run in (run_a, run_b):
        if not run.exists():
            raise FileNotFoundError(f"Could not find run: {run}")
    if run_a.is_file() and run_b.is_file():
        a = read_hash_file(run_a)
        b = read_hash_file(run_b)
        return [compare_files(a.process, a, b, samples)]
    if run_a.is_dir() and run_b.is_dir():
        files_a = _hash_files(run_a)
        files_b = _hash_files(run_b)
        comparisons = []
        for name in sorted(files_a.keys() | files_b.keys()):
            a = read_hash_file(files_a[name]) if name in files_a else None
            b = read_hash_file(files_b[name]) if name in files_b else None
            label = f"{(a or b).process} ({name})"
            if a is None or b is None:
                comparisons.append(ProcessComparison(label, a, b, None))
            else:
                comparisons.append(compare_files(label, a, b, samples))
        return comparisons
    raise HashFileError(f"{run_a} and {run_b}: compare two hash files or two directories of them")


def _describe(line: HashLine) -> str:
    kind = _KIND_LABELS.get(line.kind, line.kind)
    return f"{kind} {line.name!r} (sequence {line.sequence}): {line.hash}, line {line.line_number}"


def _counted(count: int, noun: str) -> str:
    return f"{count} {noun}" if count == 1 else f"{count} {noun}s"


def _steps(file: HashFile) -> int:
    return len({(line.run, line.step) for line in file.lines})


def format_comparison(comparison: ProcessComparison) -> list[str]:
    """
    The report's lines for one process
    """
    if comparison.a is None:
        return [f"{comparison.label}: only in run b ({comparison.b.path})"]
    if comparison.b is None:
        return [f"{comparison.label}: only in run a ({comparison.a.path})"]

    ignored = "; samples ignored" if comparison.samples_ignored else ""
    difference = comparison.difference
    if difference is None:
        a = comparison.a
        lines = _counted(comparison.compared, "line")
        return [f"{comparison.label}: identical ({lines} over {_counted(_steps(a), 'step')}{ignored})"]

    first = difference.first()
    report = [f"{comparison.label}: differs at run {first.run}, step {first.step}{ignored}"]
    match difference.kind:
        case DifferenceKind.HASH:
            report.append(f"  a: {_describe(difference.a)}")
            report.append(f"  b: {_describe(difference.b)}")
        case DifferenceKind.ITEM:
            report.append("  the runs have different items here:")
            report.append(f"  a: run {difference.a.run}, step {difference.a.step}, {_describe(difference.a)}")
            report.append(f"  b: run {difference.b.run}, step {difference.b.step}, {_describe(difference.b)}")
        case DifferenceKind.A_ENDS:
            report.append("  run a ends here; run b goes on with:")
            report.append(f"  b: {_describe(difference.b)}")
        case DifferenceKind.B_ENDS:
            report.append("  run b ends here; run a goes on with:")
            report.append(f"  a: {_describe(difference.a)}")
    if difference.is_sample():
        report.append(f"  {SAMPLE_NOTE}")
    return report
