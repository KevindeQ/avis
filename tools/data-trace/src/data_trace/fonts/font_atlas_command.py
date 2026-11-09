from argparse import ArgumentParser
import logging
from pathlib import Path

from data_trace.command import Command

logger = logging.getLogger()

DEFAULT_FONT = Path(__file__).resolve().parents[3] / "resources" / "fonts" / "NotoSans-VF.ttf"


class FontAtlasCommand(Command):
    """
    Bakes the label font into data/assets/fonts/labels.png, labels@2x.png and labels.json (design doc 08 §8.1, 13 §5).
    Run by hand when the font or the glyph set changes; the output is checked in. Needs the `fonts` dependency group:
    uv run --group fonts dt font-atlas
    """

    @staticmethod
    def name() -> str:
        return "font-atlas"

    @staticmethod
    def init_arguments(arg_parser: ArgumentParser):
        arg_parser.add_argument("--font", default=str(DEFAULT_FONT), help="TrueType or OpenType font to bake")
        arg_parser.add_argument(
            "--output",
            default="data/assets/fonts/labels",
            help="output path without extension: <output>.png, <output>@2x.png and <output>.json",
        )
        arg_parser.add_argument("--pixel-height", type=int, default=14, help="em size in pixels at 1x")

    def run(self, settings) -> int:
        from data_trace.fonts.atlas import bake, write_atlas

        atlas = bake(Path(settings.font), settings.pixel_height)
        written = write_atlas(atlas, Path(settings.output))
        logger.info(
            "Baked %s at %d px: %d glyphs, %d kerning pairs, %dx%d at 1x",
            atlas.font_name,
            atlas.pixel_height,
            len(atlas.glyphs),
            len(atlas.kerning),
            atlas.width_2x // 2,
            atlas.height_2x // 2,
        )
        for path in written:
            logger.info("Wrote %s", path)
        return 0
