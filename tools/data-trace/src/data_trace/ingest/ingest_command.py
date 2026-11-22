"""
dt ingest <configuration.yaml>: converts one recording into a sequence pack through its adapter (04b §2.3)
"""

from argparse import ArgumentParser
import logging
from pathlib import Path

import yaml

from data_trace.command import Command
from data_trace.exceptions import ConfigurationError

logger = logging.getLogger()

INGEST_VERSION = 1
KNOWN_KEYS = {"avis_ingest", "adapter", "source", "sequence", "output", "products", "frames", "cameras", "sick", "fused_points", "class_table"}


def ingest(configuration: dict, base: Path = Path(".")):
    if configuration.get("avis_ingest") != INGEST_VERSION:
        raise ConfigurationError(f"An ingest configuration starts with \"avis_ingest: {INGEST_VERSION}\"")
    unknown = set(configuration) - KNOWN_KEYS
    if unknown:
        raise ConfigurationError(f"Unknown keys in the ingest configuration: {sorted(unknown)}")
    if configuration.get("adapter") != "kitti360":
        raise ConfigurationError(f"Unknown adapter \"{configuration.get('adapter')}\"; known adapters: kitti360")

    from data_trace.adapters.kitti360.adapter import Kitti360Adapter, Kitti360Options

    def path(key: str) -> Path:
        value = Path(configuration[key])
        return value if value.is_absolute() else base / value

    frames = configuration.get("frames") or {}
    options = Kitti360Options(
        source=path("source"), sequence=configuration["sequence"], output=path("output"),
        products=configuration.get("products", "provided"),
        first_frame=frames.get("first"), last_frame=frames.get("last"),
        sick=configuration.get("sick", True), fused_points=configuration.get("fused_points", True),
        class_table=path("class_table") if "class_table" in configuration else None)
    if "cameras" in configuration:
        options.cameras = list(configuration["cameras"])
    return Kitti360Adapter(options).run()


class IngestCommand(Command):
    @staticmethod
    def name() -> str:
        return "ingest"

    @staticmethod
    def init_arguments(arg_parser: ArgumentParser):
        arg_parser.add_argument("config", help="the ingest configuration (YAML)")

    def run(self, settings) -> int:
        config_path = Path(settings.config)
        if not config_path.is_file():
            raise FileNotFoundError(f"Could not find the ingest configuration: {config_path}")
        with open(config_path, encoding="utf-8") as file:
            configuration = yaml.safe_load(file)
        writer = ingest(configuration, base=config_path.parent)
        for name, result in writer.results.items():
            logger.info(f"{result:9} {name}")
        return 0
