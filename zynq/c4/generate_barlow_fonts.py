#!/usr/bin/env python3
"""Bake Barlow Semi Condensed glyphs into static LVGL A8 font data."""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont


SIZES = (17, 20, 24, 34)
CODEPOINTS = tuple(range(32, 127)) + (0x00B0, 0x00B1, 0x00B5, 0x00B7,
                                     0x00D7, 0x0394, 0x03A9, 0x2212)
FACES = (("regular", "Regular"), ("medium", "Medium"))


def pack_a8(image: Image.Image) -> tuple[bytes, int]:
    width, height = image.size
    stride = width
    packed = bytearray(stride * height)
    pixels = image.load()
    for y in range(height):
        for x in range(width):
            packed[y * stride + x] = pixels[x, y]
    return bytes(packed), stride


def render_face(source: Path, face: str) -> tuple[str, str]:
    digest = hashlib.sha256(source.read_bytes()).hexdigest()
    with TTFont(source) as ttf:
        cmap = ttf.getBestCmap()
    tables: list[str] = []
    for size_index, size in enumerate(SIZES):
        font = ImageFont.truetype(str(source), size)
        ascent, descent = font.getmetrics()
        bitmap = bytearray()
        glyphs: list[tuple[int, int, int, int, int, int, int, int]] = []
        for codepoint in CODEPOINTS:
            if codepoint not in cmap:
                continue
            character = chr(codepoint)
            mask = font.getmask(character)
            if character != " " and mask.getbbox() is None:
                continue
            advance = int(round(font.getlength(character) * 16))
            if character == " ":
                glyphs.append((codepoint, len(bitmap), advance, 0, 0, 0, 0, 0))
                continue
            left, top, right, bottom = font.getbbox(character, anchor="ls")
            width = right - left
            height = bottom - top
            image = Image.new("L", (width, height), 0)
            ImageDraw.Draw(image).text((-left, -top), character, font=font,
                                       fill=255, anchor="ls")
            packed, stride = pack_a8(image)
            offset_y = -bottom
            if not -128 <= left <= 127 or not -128 <= offset_y <= 127:
                raise ValueError(f"glyph offsets exceed the LVGL descriptor for U+{codepoint:04X}")
            bitmap_offset = len(bitmap)
            bitmap.extend(packed)
            glyphs.append((codepoint, bitmap_offset, advance, width, height, stride,
                           left, offset_y))

        prefix = f"c4_{face}_{size}"
        tables.append(f"static const FreescopeC4BakedGlyph {prefix}_glyphs[] = {{\n")
        for glyph in glyphs:
            cp, offset, advance, width, height, stride, offset_x, offset_y = glyph
            tables.append(
                f"    {{{cp}u, {offset}u, {advance}u, {width}u, {height}u, "
                f"{stride}u, {offset_x}, {offset_y}}},\n"
            )
        tables.append("};\n")
        tables.append(f"static const uint8_t {prefix}_bitmap[] = {{\n")
        for start in range(0, len(bitmap), 16):
            values = ", ".join(f"0x{value:02x}u" for value in bitmap[start:start + 16])
            tables.append(f"    {values},\n")
        tables.append("};\n")
        tables.append(
            f"static const FreescopeC4BakedFont {prefix} = "
            f"{{{prefix}_glyphs, {prefix}_bitmap, {len(glyphs)}u, {ascent + descent}u, {descent}u}};\n"
        )

    tables.append(
        "\nconst FreescopeC4BakedFont freescope_c4_barlow_" + face + "[4] = {\n"
        + "    " + ", ".join(f"c4_{face}_{size}" for size in SIZES) + "\n};\n"
    )
    return "\n".join(tables), digest


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--assets", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    tables = []
    digests = []
    for face, style in FACES:
        source = args.assets / f"BarlowSemiCondensed-{style}.ttf"
        if not source.is_file():
            raise FileNotFoundError(source)
        table, digest = render_face(source, face)
        tables.append(table)
        digests.append(digest)
    args.output.write_text(
        "/* Generated static A8 glyph data for LVGL 9.3. */\n"
        + "/* Source SHA-256: " + " ".join(digests) + " */\n"
        + '#include "barlow_font_data.h"\n\n'
        + "\n".join(tables),
        encoding="utf-8",
        newline="\n",
    )
    print("Barlow font source SHA-256 " + " ".join(digests))


if __name__ == "__main__":
    main()
