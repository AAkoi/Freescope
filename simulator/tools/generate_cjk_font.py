#!/usr/bin/env python3
"""Bake a compact static LVGL A8 CJK fallback font containing only the UI glyphs used by ui_i18n.cpp."""
from __future__ import annotations

import argparse
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

SIZES = (14, 17, 20, 24)


def collect_codepoints(i18n_cpp: Path) -> list[int]:
    text = i18n_cpp.read_text(encoding="utf-8")
    # Include all non-ASCII characters from ui_i18n.cpp plus "中文" and common punctuation.
    extra = "中文（）·—↔"
    cps = sorted({ord(ch) for ch in (text + extra) if ord(ch) >= 0x2000})
    return cps


def pack_a8(image: Image.Image) -> tuple[bytes, int]:
    width, height = image.size
    packed = bytearray(width * height)
    pixels = image.load()
    for y in range(height):
        for x in range(width):
            packed[y * width + x] = pixels[x, y]
    return bytes(packed), width


def generate(font_path: Path, i18n_cpp: Path, out_hpp: Path, out_cpp: Path) -> None:
    codepoints = collect_codepoints(i18n_cpp)
    out_hpp.write_text(
        """#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::ui {

struct BakedCjkGlyph {
    std::uint32_t codepoint;
    std::uint32_t bitmap_offset;
    std::uint16_t advance_8_4;
    std::uint8_t width;
    std::uint8_t height;
    std::uint8_t stride;
    std::int8_t offset_x;
    std::int8_t offset_y;
};

struct BakedCjkFont {
    const BakedCjkGlyph* glyphs;
    const std::uint8_t* bitmap;
    std::size_t glyph_count;
    std::uint8_t line_height;
    std::uint8_t baseline;
};

extern const BakedCjkFont kBakedCjkFonts[4];
inline constexpr int kBakedCjkSizes[4] = {14, 17, 20, 24};

} // namespace freescope::ui
""",
        encoding="utf-8",
    )

    lines: list[str] = [
        "/* Baked A8 CJK UI glyph bitmaps derived from Noto Sans SC (SIL Open Font License 1.1).",
        " * Copyright 2014-2021 Adobe (http://www.adobe.com/), Copyright 2014-2021 Google LLC.",
        " * Licensed under the SIL Open Font License, Version 1.1 (see simulator/assets/fonts/OFL-NotoSansSC.txt). */",
        f'#include "{out_hpp.name}"',
        "",
        "namespace freescope::ui {",
        "namespace {",
        "",
    ]
    total_bitmap = 0
    for size in SIZES:
        font = ImageFont.truetype(str(font_path), size)
        ascent, descent = font.getmetrics()
        bitmap = bytearray()
        glyphs: list[tuple[int, int, int, int, int, int, int, int]] = []
        for cp in codepoints:
            ch = chr(cp)
            mask = font.getmask(ch)
            if mask.getbbox() is None:
                continue
            advance = int(round(font.getlength(ch) * 16))
            left, top, right, bottom = font.getbbox(ch, anchor="ls")
            width = right - left
            height = bottom - top
            if width <= 0 or height <= 0:
                continue
            image = Image.new("L", (width, height), 0)
            ImageDraw.Draw(image).text((-left, -top), ch, font=font, fill=255, anchor="ls")
            packed, stride = pack_a8(image)
            offset_y = -bottom
            if not -128 <= left <= 127 or not -128 <= offset_y <= 127:
                raise ValueError(f"Glyph U+{cp:04X} size {size} offset out of range")
            offset = len(bitmap)
            bitmap.extend(packed)
            glyphs.append((cp, offset, advance, width, height, stride, left, offset_y))
        total_bitmap += len(bitmap)
        prefix = f"kCjk{size}"
        lines.append(f"const BakedCjkGlyph {prefix}Glyphs[] = {{")
        for g in glyphs:
            lines.append(
                f"    {{{g[0]}u, {g[1]}u, {g[2]}u, {g[3]}u, {g[4]}u, {g[5]}u, {g[6]}, {g[7]}}},"
            )
        lines.append("};")
        lines.append(f"const std::uint8_t {prefix}Bitmap[] = {{")
        for i in range(0, len(bitmap), 16):
            vals = ", ".join(f"0x{b:02x}u" for b in bitmap[i : i + 16])
            lines.append(f"    {vals},")
        lines.append("};")
        lines.append(
            f"const BakedCjkFont {prefix} = {{{prefix}Glyphs, {prefix}Bitmap, "
            f"{len(glyphs)}u, {ascent + descent}u, {descent}u}};"
        )
        lines.append("")

    lines.extend([
        "} // namespace",
        "",
        "const BakedCjkFont kBakedCjkFonts[4] = {",
        "    kCjk14, kCjk17, kCjk20, kCjk24,",
        "};",
        "",
        "} // namespace freescope::ui",
        "",
    ])
    out_cpp.write_text("\n".join(lines), encoding="utf-8")
    print(f"Baked {len(codepoints)} CJK glyphs across {SIZES}, total bitmap = {total_bitmap} B")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--i18n", type=Path, required=True)
    parser.add_argument("--out-hpp", type=Path, required=True)
    parser.add_argument("--out-cpp", type=Path, required=True)
    args = parser.parse_args()
    generate(args.font, args.i18n, args.out_hpp, args.out_cpp)


if __name__ == "__main__":
    main()
