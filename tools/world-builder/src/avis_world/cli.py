"""The ``avis-world`` command line: ``plan``, ``build`` and ``inspect`` (04b §11)."""

from __future__ import annotations

from argparse import ArgumentParser
import logging
from pathlib import Path
import sys

from avis_world import __version__

logger = logging.getLogger("avis_world")


class NotImplementedYet(Exception):
    pass


def _plan(arguments) -> int:
    raise NotImplementedYet("the plan step comes with task 18.4")


def _build(arguments) -> int:
    raise NotImplementedYet("building a world comes with tasks 18.4 to 18.8")


def _inspect(arguments) -> int:
    raise NotImplementedYet("inspecting a world asset pack comes with task 18.10")


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(prog="avis-world", description="Converts canonical recordings into world asset packs")
    parser.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    parser.add_argument("--verbose", "-v", action="store_true", help="log debug messages")
    commands = parser.add_subparsers(dest="command", required=True)

    plan = commands.add_parser("plan", help="print what every stage will do, before anything runs")
    plan.add_argument("configuration", type=Path, help="the pipeline configuration (YAML)")
    plan.set_defaults(run=_plan)

    build = commands.add_parser("build", help="run the plan and write a world asset pack")
    build.add_argument("configuration", type=Path, help="the pipeline configuration (YAML)")
    build.add_argument("--output", "-o", type=Path, required=True, help="the world asset pack's directory")
    build.add_argument("--threads", type=int, default=1, help="worker threads, across tiles only")
    build.set_defaults(run=_build)

    inspect = commands.add_parser("inspect", help="print a world asset pack's manifest and verify its hashes")
    inspect.add_argument("pack", type=Path, help="the world asset pack's directory")
    inspect.set_defaults(run=_inspect)

    return parser


def main(argv: list[str] | None = None) -> int:
    arguments = make_parser().parse_args(argv)
    logging.basicConfig(
        level=logging.DEBUG if arguments.verbose else logging.INFO,
        format="%(levelname)s %(name)s: %(message)s",
    )
    try:
        return arguments.run(arguments)
    except NotImplementedYet as error:
        logger.error("%s: %s", arguments.command, error)
        return 2


if __name__ == "__main__":
    sys.exit(main())
