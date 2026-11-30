#!/usr/bin/env python3
"""Generate a small fixed bitmap from the simulator's Barlow font.

The target does not need a font rasterizer.  This script is run by the build
wrapper and converts the licensed Barlow Semi Condensed Medium face into a
deterministic 16 x 24 one-bit glyph table for printable ASCII.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


def generate(source: Path, output: Path) -> None:
    font = ImageFont.truetype(str(source), 20)
    glyphs: list[list[int]] = []
    for codepoint in range(32, 127):
        image = Image.new("1", (16, 24), 0)
        draw = ImageDraw.Draw(image)
        # The fixed cell makes host and ARM output identical.  Barlow's
        # advance is wider than this cell for a few glyphs, so clip by design.
        draw.text((0, -1), chr(codepoint), fill=1, font=font, stroke_width=0)
        rows: list[int] = []
        for y in range(24):
            row = 0
            for x in range(16):
                if image.getpixel((x, y)):
                    row |= 1 << (15 - x)
            rows.append(row)
        glyphs.append(rows)

    digest = hashlib.sha256(source.read_bytes()).hexdigest()
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("w", encoding="utf-8", newline="\n") as stream:
        stream.write("/* Generated from simulator/assets/fonts/BarlowSemiCondensed-Medium.ttf. */\n")
        stream.write(f"/* Source SHA-256: {digest} */\n")
        stream.write("#ifndef FREESCOPE_BARLOW_FONT_GENERATED_H\n#define FREESCOPE_BARLOW_FONT_GENERATED_H\n\n")
        stream.write("#include <stdint.h>\n\n#define FREESCOPE_FONT_FIRST 32u\n#define FREESCOPE_FONT_COUNT 95u\n#define FREESCOPE_FONT_WIDTH 16u\n#define FREESCOPE_FONT_HEIGHT 24u\n\n")
        stream.write("static const uint16_t freescope_barlow_glyphs[FREESCOPE_FONT_COUNT][FREESCOPE_FONT_HEIGHT] = {\n")
        for index, rows in enumerate(glyphs):
            stream.write("    {")
            stream.write(", ".join(f"0x{row:04x}u" for row in rows))
            stream.write("}")
            stream.write(",\n" if index + 1 < len(glyphs) else "\n")
        stream.write("};\n\n#endif\n")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    generate(args.source, args.output)


if __name__ == "__main__":
    main()
