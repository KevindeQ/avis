"""
Writes the tiny synthetic sequence pack (data_trace.testing.straight_drive) to tests/data/dataset/ at the repository's
root, where the C++ readers' tests (task 16.8) read it. With --check it compares a fresh copy with the checked-in one
instead and exits with 1 when they differ.
"""

import argparse
from pathlib import Path
import sys
import tempfile

from data_trace.testing.straight_drive import SEQUENCE, write_straight_drive

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_OUTPUT = REPOSITORY_ROOT / "tests" / "data" / "dataset"


def differences(expected: Path, actual: Path) -> list[str]:
    expected_files = {path.name for path in expected.iterdir() if path.is_file()} if expected.is_dir() else set()
    actual_files = {path.name for path in actual.iterdir() if path.is_file()}
    problems = [f"{name}: missing" for name in sorted(actual_files - expected_files)]
    problems += [f"{name}: not written by the generator" for name in sorted(expected_files - actual_files)]
    problems += [
        f"{name}: differs" for name in sorted(actual_files & expected_files)
        if (expected / name).read_bytes() != (actual / name).read_bytes()]
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="the directory that holds the pack")
    parser.add_argument("--check", action="store_true", help="compare with the existing pack instead of writing")
    arguments = parser.parse_args()

    if not arguments.check:
        writer = write_straight_drive(arguments.output)
        for name, result in writer.results.items():
            print(f"{result:9} {writer.directory / name}")
        return 0

    with tempfile.TemporaryDirectory() as temporary:
        write_straight_drive(Path(temporary))
        problems = differences(arguments.output / SEQUENCE, Path(temporary) / SEQUENCE)
    for problem in problems:
        print(problem)
    print("The fixture is up to date" if not problems else "The fixture is out of date: run scripts/make_sequence_fixture.py")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
