"""
avis-hashdiff <run-a> <run-b> [--camera-and-lidar compare|ignore]: compares two runs' --record-hashes files per
process and reports the first step and item where they differ (design doc 03 §6, 13 §6).

Exit codes: 0 every process identical, 1 a difference or a file in one run only, 2 an error (a missing run, a file
that isn't a hash file, a line that can't be read).
"""

from argparse import ArgumentParser
from pathlib import Path
import sys

from data_trace.exceptions import HashFileError
from data_trace.hashdiff.compare import SampleMode, compare_runs, format_comparison

EXIT_IDENTICAL = 0
EXIT_DIFFERENT = 1
EXIT_ERROR = 2


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(
        prog="avis-hashdiff",
        description="Compare two runs' --record-hashes files per process and report the first difference",
    )
    parser.add_argument("run_a", type=Path, help="a hash file, or a directory of them (one per process)")
    parser.add_argument("run_b", type=Path, help="the other run's, paired by file name")
    parser.add_argument(
        "--camera-and-lidar",
        choices=[mode.value for mode in SampleMode],
        default=SampleMode.COMPARE.value,
        help="sample hashes are comparable only on the same GPU and driver: compare them (the default; a mismatch "
        "says so) or ignore them",
    )
    return parser


def run(arguments: list[str]) -> int:
    settings = make_parser().parse_args(arguments)
    try:
        comparisons = compare_runs(settings.run_a, settings.run_b, SampleMode(settings.camera_and_lidar))
    except (HashFileError, FileNotFoundError, NotADirectoryError, PermissionError) as error:
        print(f"avis-hashdiff: {error}", file=sys.stderr)
        return EXIT_ERROR

    for comparison in comparisons:
        for line in format_comparison(comparison):
            print(line)
    return EXIT_IDENTICAL if all(comparison.identical() for comparison in comparisons) else EXIT_DIFFERENT


def main():
    sys.exit(run(sys.argv[1:]))


if __name__ == "__main__":
    main()
