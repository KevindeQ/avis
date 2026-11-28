"""The ``avis-world`` command line: ``plan``, ``build`` and ``inspect`` (04b §11)."""

from __future__ import annotations

from argparse import ArgumentParser
import logging
from pathlib import Path
import sys

from avis_world import __version__
from avis_world.pack import PackError, write_pack
from avis_world.pack_inspect import InspectError, add_arguments as add_inspect_arguments, run as run_inspect
from avis_world.plan import ConfigurationError, Plan, PlanError, check_plan, format_plan, load_configuration, make_plan
from avis_world.recording import RecordingError
from avis_world.stages import BuildContext

logger = logging.getLogger("avis_world")


class NotImplementedYet(Exception):
    pass


def _make_plan(arguments) -> Plan:
    configuration = load_configuration(arguments.configuration)
    plan = make_plan(configuration, pack=arguments.pack)
    sys.stdout.write(format_plan(plan))
    sys.stdout.flush()
    return check_plan(plan)


def _plan(arguments) -> int:
    _make_plan(arguments)
    return 0


def _build(arguments) -> int:
    plan = _make_plan(arguments)
    if plan.pending:
        tasks = ", ".join(sorted({stage.comes_with for stage in plan.pending}))
        raise NotImplementedYet(f"the plan needs stages that come with task {tasks}; nothing was run")
    if arguments.threads < 1:
        raise ConfigurationError(f"--threads must be at least 1, not {arguments.threads}")
    context = BuildContext(recording=plan.recording, plan=plan, output=arguments.output, threads=arguments.threads)
    try:
        for stage in plan.stages:
            if not stage.skipped:
                logger.info("%s: %s", stage.stage, stage.method)
                stage.make().run(context)
        summary = write_pack(context, arguments.output)
    finally:
        context.close()
    for warning in context.warnings:
        logger.warning("build: %s", warning)
    sys.stdout.write(f"Wrote {summary['world_id']} to {arguments.output}: {summary['tiles']} tiles, "
                     f"{summary['lods']} LOD cells; manifest hash {summary['manifest_hash']}\n")
    return 0


def _inspect(arguments) -> int:
    return run_inspect(arguments)


def make_parser() -> ArgumentParser:
    parser = ArgumentParser(prog="avis-world", description="Converts canonical recordings into world asset packs")
    parser.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    parser.add_argument("--verbose", "-v", action="store_true", help="log debug messages")
    commands = parser.add_subparsers(dest="command", required=True)

    plan = commands.add_parser("plan", help="print what every stage will do, before anything runs")
    plan.add_argument("configuration", type=Path, help="the pipeline configuration (YAML)")
    plan.add_argument("--pack", type=Path, help="the canonical recording to plan for, instead of the configuration's source")
    plan.set_defaults(run=_plan)

    build = commands.add_parser("build", help="run the plan and write a world asset pack")
    build.add_argument("configuration", type=Path, help="the pipeline configuration (YAML)")
    build.add_argument("--pack", type=Path, help="the canonical recording to build from, instead of the configuration's source")
    build.add_argument("--output", "-o", type=Path, required=True, help="the world asset pack's directory")
    build.add_argument("--threads", type=int, default=1, help="workers across tiles (processes); the pack doesn't depend on it (04b §10)")
    build.set_defaults(run=_build)

    inspect = commands.add_parser("inspect", help="print a world asset pack's manifest and verify its hashes; "
                                                  "export a tile as PLY or glTF")
    add_inspect_arguments(inspect)
    inspect.set_defaults(run=_inspect)

    return parser


def main(argv: list[str] | None = None) -> int:
    arguments = make_parser().parse_args(argv)
    logging.basicConfig(
        level=logging.DEBUG if arguments.verbose else logging.INFO,
        format="%(levelname)s %(name)s: %(message)s",
    )
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")  # product sources and caveats may not fit the console's code page
    try:
        return arguments.run(arguments)
    except PlanError as error:
        for message in error.plan.errors:
            logger.error("%s: %s", arguments.command, message)
        return 1
    except (ConfigurationError, RecordingError, PackError, InspectError, OSError) as error:
        logger.error("%s: %s", arguments.command, error)
        return 1
    except NotImplementedYet as error:
        logger.error("%s: %s", arguments.command, error)
        return 2


if __name__ == "__main__":
    sys.exit(main())
