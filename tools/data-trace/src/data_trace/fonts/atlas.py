"""
Bakes a font into the label atlas of the Visualizer (design doc 08 §8.1, 13 §5): two bitmaps, at 1x and 2x, of white
glyphs whose alpha is their coverage, and one JSON file of glyph metrics shared by both.

Everything is rasterised at 2x on cells aligned to even pixels, and the 1x bitmap is the 2x one reduced by 2, so the
two have the same layout and the same normalised uv rectangles. Metrics are in 1x pixels at `pixel_height`, the em
size, with y pointing up from the baseline. Advances and kerning come from HarfBuzz, unhinted, so a label laid out
from them has the same width at either scale.
"""

from dataclasses import dataclass, field
import json
import math
from pathlib import Path

from data_trace.exceptions import FontAtlasError

ATLAS_FORMAT = 1

# Latin-1 (printable ASCII and U+00A0 to U+00FF, which hold ·, ± and °) plus the en dash, which format_label writes for
# a missing value (08 §8.1)
DEFAULT_CODEPOINTS = [*range(0x20, 0x7F), *range(0xA0, 0x100), 0x2013]

PADDING_2X = 4  # pixels between cells at 2x: 2 at 1x, so linear filtering never reaches a neighbour
SOLID_SIZE_2X = 8  # the white block for background quads
ATLAS_WIDTH_2X = 512


@dataclass
class Glyph:
    codepoint: int
    advance: float  # 1x pixels
    # The bitmap's box at 2x, relative to the pen on the baseline, y down (Pillow's): even coordinates
    left: int = 0
    top: int = 0
    right: int = 0
    bottom: int = 0
    # Its cell in the 2x atlas
    x: int = 0
    y: int = 0

    @property
    def width(self) -> int:
        return self.right - self.left

    @property
    def height(self) -> int:
        return self.bottom - self.top


@dataclass
class Atlas:
    font_name: str
    source: str
    pixel_height: int
    ascender: float
    descender: float
    line_height: float
    width_2x: int
    height_2x: int
    glyphs: list[Glyph]
    kerning: list[tuple[int, int, float]]
    solid: tuple[int, int] = (0, 0)  # the solid block's cell at 2x
    bitmap_2x: object = field(default=None, repr=False)  # PIL.Image, mode "L"


def _even_floor(value: int) -> int:
    return value - (value % 2)


def _even_ceil(value: int) -> int:
    return value + (value % 2)


def _round(value: float) -> float:
    return round(value, 4)


def _shape_advance(hb, font, text: str) -> int:
    buffer = hb.Buffer()
    buffer.add_str(text)
    buffer.guess_segment_properties()
    hb.shape(font, buffer, {"liga": False, "clig": False, "kern": True})
    return sum(position.x_advance for position in buffer.glyph_positions)


def _pack(glyphs: list[Glyph]) -> tuple[int, tuple[int, int]]:
    """Shelf packing at 2x, tallest first, after the solid block. Returns the height and the solid block's cell."""
    x = PADDING_2X
    y = PADDING_2X
    shelf = SOLID_SIZE_2X
    solid = (x, y)
    x += SOLID_SIZE_2X + PADDING_2X
    for glyph in sorted(glyphs, key=lambda item: (-item.height, item.codepoint)):
        if glyph.width == 0 or glyph.height == 0:
            continue
        if x + glyph.width + PADDING_2X > ATLAS_WIDTH_2X:
            x = PADDING_2X
            y += shelf + PADDING_2X
            shelf = 0
        glyph.x = x
        glyph.y = y
        x += glyph.width + PADDING_2X
        shelf = max(shelf, glyph.height)
    height = y + shelf + PADDING_2X
    # A multiple of 8 at 2x keeps the 1x height even, and a power of two suits every GPU
    return 1 << max(3, math.ceil(math.log2(height))), solid


def bake(font_path: Path, pixel_height: int, codepoints: list[int] | None = None) -> Atlas:
    """Rasterises the glyphs and measures their metrics. Every codepoint must be in the font."""
    from PIL import Image, ImageDraw, ImageFont
    import uharfbuzz as hb

    if pixel_height <= 0:
        raise FontAtlasError(f"The pixel height must be positive, got {pixel_height}")
    if not font_path.is_file():
        raise FileNotFoundError(f"Could not find the font: {font_path}")
    codepoints = sorted(set(codepoints or DEFAULT_CODEPOINTS))

    face = hb.Face(hb.Blob.from_file_path(str(font_path)))
    shaper = hb.Font(face)
    missing = [codepoint for codepoint in codepoints if shaper.get_nominal_glyph(codepoint) is None]
    if missing:
        listed = ", ".join(f"U+{codepoint:04X}" for codepoint in missing)
        raise FontAtlasError(f"{font_path.name} has no glyph for {listed}")

    to_pixels = pixel_height / face.upem
    extents = shaper.get_font_extents("ltr")
    raster = ImageFont.truetype(str(font_path), pixel_height * 2)
    font_name = " ".join(part for part in raster.getname() if part)

    glyphs: list[Glyph] = []
    for codepoint in codepoints:
        character = chr(codepoint)
        glyph = Glyph(codepoint=codepoint, advance=_round(_shape_advance(hb, shaper, character) * to_pixels))
        if not character.isspace() and codepoint != 0xA0:
            left, top, right, bottom = raster.getbbox(character, anchor="ls")
            if right > left and bottom > top:
                glyph.left = _even_floor(left)
                glyph.top = _even_floor(top)
                glyph.right = _even_ceil(right)
                glyph.bottom = _even_ceil(bottom)
        glyphs.append(glyph)

    height, solid = _pack(glyphs)
    bitmap = Image.new("L", (ATLAS_WIDTH_2X, height), 0)
    draw = ImageDraw.Draw(bitmap)
    draw.rectangle((solid[0], solid[1], solid[0] + SOLID_SIZE_2X - 1, solid[1] + SOLID_SIZE_2X - 1), fill=255)
    for glyph in glyphs:
        if glyph.width != 0:
            draw.text((glyph.x - glyph.left, glyph.y - glyph.top), chr(glyph.codepoint), fill=255, font=raster,
                      anchor="ls")

    advances = {glyph.codepoint: _shape_advance(hb, shaper, chr(glyph.codepoint)) for glyph in glyphs}
    kerning = []
    for left in codepoints:
        for right in codepoints:
            pair = _shape_advance(hb, shaper, chr(left) + chr(right)) - advances[left] - advances[right]
            if pair != 0:
                kerning.append((left, right, _round(pair * to_pixels)))

    return Atlas(
        font_name=font_name,
        source=font_path.name,
        pixel_height=pixel_height,
        ascender=_round(extents.ascender * to_pixels),
        descender=_round(extents.descender * to_pixels),
        line_height=_round((extents.ascender - extents.descender + extents.line_gap) * to_pixels),
        width_2x=ATLAS_WIDTH_2X,
        height_2x=height,
        glyphs=glyphs,
        kerning=kerning,
        solid=solid,
        bitmap_2x=bitmap,
    )


def render_metrics(atlas: Atlas) -> str:
    """The JSON metrics: 1x pixels, y up from the baseline, uv rectangles normalised (u0, v0 top left, u1, v1)."""

    def uv(x: int, y: int, width: int, height: int) -> list[float]:
        return [
            round(x / atlas.width_2x, 6),
            round(y / atlas.height_2x, 6),
            round((x + width) / atlas.width_2x, 6),
            round((y + height) / atlas.height_2x, 6),
        ]

    # The solid block's centre half, so filtering never reaches its edge
    quarter = SOLID_SIZE_2X // 4
    document = {
        "avis_font_atlas": ATLAS_FORMAT,
        "font": atlas.font_name,
        "source": atlas.source,
        "pixel_height": atlas.pixel_height,
        "ascender": atlas.ascender,
        "descender": atlas.descender,
        "line_height": atlas.line_height,
        "width": atlas.width_2x // 2,
        "height": atlas.height_2x // 2,
        "solid": uv(atlas.solid[0] + quarter, atlas.solid[1] + quarter, SOLID_SIZE_2X // 2, SOLID_SIZE_2X // 2),
        "glyphs": [
            {
                "codepoint": glyph.codepoint,
                "advance": glyph.advance,
                "bearing": [glyph.left // 2, -glyph.top // 2],
                "size": [glyph.width // 2, glyph.height // 2],
                "uv": uv(glyph.x, glyph.y, glyph.width, glyph.height) if glyph.width != 0 else [0, 0, 0, 0],
            }
            for glyph in atlas.glyphs
        ],
        "kerning": [[left, right, amount] for left, right, amount in atlas.kerning],
    }
    # One glyph or kerning pair per line, so diffs stay readable when the font or the glyph set changes
    glyphs = document.pop("glyphs")
    kerning = document.pop("kerning")
    lines = [f' "{key}": {json.dumps(value)},' for key, value in document.items()]
    lines.append(' "glyphs": [')
    lines.append(",\n".join(f"  {json.dumps(glyph)}" for glyph in glyphs))
    lines.append(" ],")
    lines.append(' "kerning": [')
    lines.append(",\n".join(f"  {json.dumps(pair)}" for pair in kerning))
    lines.append(" ]")
    return "{\n" + "\n".join(lines) + "\n}\n"


def to_rgba(coverage):
    """White glyphs with the coverage as alpha"""
    from PIL import Image

    white = Image.new("L", coverage.size, 255)
    return Image.merge("RGBA", (white, white, white, coverage))


def write_atlas(atlas: Atlas, output_base: Path) -> list[Path]:
    """Writes <base>.png, <base>@2x.png and <base>.json; returns the paths"""
    output_base.parent.mkdir(parents=True, exist_ok=True)
    one_x = output_base.with_name(output_base.name + ".png")
    two_x = output_base.with_name(output_base.name + "@2x.png")
    metrics = output_base.with_name(output_base.name + ".json")
    to_rgba(atlas.bitmap_2x).save(two_x, optimize=True)
    to_rgba(atlas.bitmap_2x.reduce(2)).save(one_x, optimize=True)
    metrics.write_text(render_metrics(atlas), encoding="utf-8", newline="\n")
    return [one_x, two_x, metrics]
