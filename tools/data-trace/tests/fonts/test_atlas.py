import json
from pathlib import Path

import pytest

pytest.importorskip("PIL", reason="the fonts dependency group isn't installed")
pytest.importorskip("uharfbuzz", reason="the fonts dependency group isn't installed")

from PIL import Image  # noqa: E402

from data_trace.exceptions import FontAtlasError  # noqa: E402
from data_trace.fonts.atlas import DEFAULT_CODEPOINTS, bake, render_metrics, write_atlas  # noqa: E402
from data_trace.fonts.font_atlas_command import DEFAULT_FONT  # noqa: E402

SAMPLE = [ord(character) for character in " AVTo.ca1042r"] + [0xB7, 0x2013]


@pytest.fixture(scope="module")
def atlas():
    return bake(DEFAULT_FONT, 14, SAMPLE)


def test_default_glyph_set_is_latin_1_plus_en_dash():
    for character in "·±°–Aÿ ":
        assert ord(character) in DEFAULT_CODEPOINTS
    assert len(DEFAULT_CODEPOINTS) == 95 + 96 + 1


def test_bundled_font_covers_the_default_set():
    # Raises on a missing glyph; a full bake also proves the atlas fits its height
    full = bake(DEFAULT_FONT, 14)
    assert len(full.glyphs) == len(DEFAULT_CODEPOINTS)


def test_metrics_are_at_1x_with_y_up(atlas):
    metrics = json.loads(render_metrics(atlas))
    assert metrics["avis_font_atlas"] == 1
    assert metrics["pixel_height"] == 14
    assert metrics["ascender"] > 0 > metrics["descender"]
    assert metrics["width"] * 2 == atlas.width_2x
    glyphs = {glyph["codepoint"]: glyph for glyph in metrics["glyphs"]}
    assert glyphs[32]["size"] == [0, 0]
    capital = glyphs[ord("A")]
    assert 8.5 <= capital["advance"] <= 9.5  # 639 units per 1000 in Noto Sans
    assert 9 <= capital["bearing"][1] <= 11  # cap height above the baseline
    assert capital["size"][1] >= capital["bearing"][1]
    for glyph in metrics["glyphs"]:
        u0, v0, u1, v1 = glyph["uv"]
        assert 0.0 <= u0 <= u1 <= 1.0 and 0.0 <= v0 <= v1 <= 1.0


def test_kerning_comes_from_the_font(atlas):
    kerning = {(left, right): amount for left, right, amount in atlas.kerning}
    assert kerning[(ord("A"), ord("V"))] < 0
    assert kerning[(ord("T"), ord("o"))] < 0
    assert (ord("1"), ord("0")) not in kerning  # tabular figures


def test_both_scales_share_the_layout(atlas, tmp_path: Path):
    one_x, two_x, metrics_path = write_atlas(atlas, tmp_path / "labels")
    small = Image.open(one_x)
    large = Image.open(two_x)
    assert small.mode == large.mode == "RGBA"
    assert large.size == (small.width * 2, small.height * 2)
    metrics = json.loads(metrics_path.read_text(encoding="utf-8"))
    for image in (small, large):
        alpha = image.getchannel("A")
        # The solid block is opaque at the centre of its uv rectangle
        u0, v0, u1, v1 = metrics["solid"]
        assert alpha.getpixel((int((u0 + u1) / 2 * image.width), int((v0 + v1) / 2 * image.height))) == 255
        # Each glyph has ink inside its rectangle
        for glyph in metrics["glyphs"]:
            if glyph["size"] == [0, 0]:
                continue
            u0, v0, u1, v1 = glyph["uv"]
            box = (round(u0 * image.width), round(v0 * image.height), round(u1 * image.width), round(v1 * image.height))
            assert alpha.crop(box).getextrema()[1] > 0, chr(glyph["codepoint"])
        # Colour is white everywhere: the label's colour comes from the vertices
        assert image.getchannel("R").getextrema() == (255, 255)


def test_missing_glyph_is_an_error():
    with pytest.raises(FontAtlasError, match="U\\+4E00"):
        bake(DEFAULT_FONT, 14, [ord("A"), 0x4E00])


def test_missing_font_is_an_error(tmp_path: Path):
    with pytest.raises(FileNotFoundError):
        bake(tmp_path / "missing.ttf", 14)
