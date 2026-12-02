#!/usr/bin/env python3
"""Independent verification of Phase 2 PNG (Pillow pixel-exact) and Chinese PDF (pypdf + PyMuPDF)."""

from __future__ import annotations

import math
import sys
from pathlib import Path

from PIL import Image
import pypdf
import fitz  # PyMuPDF


def pack_rgb565_to_888(r: int, g: int, b: int) -> tuple[int, int, int]:
    px = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
    r5 = (px >> 11) & 0x1F
    g6 = (px >> 5) & 0x3F
    b5 = px & 0x1F
    return ((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2))


def verify_small_png_pixel_exact(path: Path) -> None:
    im = Image.open(path)
    assert im.mode == "RGB" and im.size == (64, 32), f"Unexpected PNG mode/size: {im.mode} {im.size}"
    bg = pack_rgb565_to_888(12, 16, 22)
    grid = pack_rgb565_to_888(38, 44, 56)
    ch1 = pack_rgb565_to_888(255, 235, 0)
    ch2 = pack_rgb565_to_888(48, 240, 48)
    ch3 = pack_rgb565_to_888(255, 106, 0)
    ch4 = pack_rgb565_to_888(138, 148, 255)

    pxs = im.load()
    for y in range(32):
        h_grid = (y % (32 // 8) == 0)
        for x in range(64):
            exp = grid if (h_grid or (x % (64 // 10) == 0)) else bg
            t = x / 64.0
            y1 = int(32 * (0.20 + 0.08 * math.sin(t * 25.1327)))
            y2 = int(32 * (0.42 + (0.07 if (int(t * 16.0) & 1) else -0.07)))
            y3 = int(32 * (0.64 + 0.06 * math.cos(t * 50.2655)))
            y4 = int(32 * (0.84 + 0.05 * math.sin(t * 12.5664)))
            if (y1 - 1 if y1 > 1 else 0) <= y <= y1 + 1:
                exp = ch1
            elif (y2 - 1 if y2 > 1 else 0) <= y <= y2 + 1:
                exp = ch2
            elif (y3 - 1 if y3 > 1 else 0) <= y <= y3 + 1:
                exp = ch3
            elif (y4 - 1 if y4 > 1 else 0) <= y <= y4 + 1:
                exp = ch4
            got = pxs[x, y]
            assert got == exp, f"Pixel mismatch at ({x},{y}): got {got}, expected {exp}"


def verify_chinese_pdf(path: Path, expected_pages: int, expected_substrings: list[str]) -> None:
    # 1. pypdf validation & text extraction
    reader = pypdf.PdfReader(str(path))
    assert len(reader.pages) == expected_pages, f"pypdf page count {len(reader.pages)} != {expected_pages}"
    pypdf_text = "\n".join((p.extract_text() or "") for p in reader.pages)
    for s in expected_substrings:
        assert s in pypdf_text, f"pypdf missing expected Chinese text {s!r}; extracted:\n{pypdf_text}"

    # 2. PyMuPDF (fitz) validation, text extraction, AND raster rendering check
    doc = fitz.open(str(path))
    assert len(doc) == expected_pages, f"PyMuPDF page count {len(doc)} != {expected_pages}"
    fitz_text = "\n".join(page.get_text("text") for page in doc)
    for s in expected_substrings:
        assert s in fitz_text, f"PyMuPDF missing expected Chinese text {s!r}; extracted:\n{fitz_text}"
    pix = doc[0].get_pixmap(dpi=72)
    assert pix.width > 500 and pix.height > 700, f"Unexpected rendered PDF size: {pix.width}x{pix.height}"
    # Verify page is visibly rendered (not blank white)
    non_white = sum(1 for b in pix.samples if b < 245)
    assert non_white > 10000, f"PDF page 1 appears blank (non_white={non_white})"
    doc.close()


def main() -> int:
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(".")
    verify_small_png_pixel_exact(out_dir / "phase2_small_64x32.png")
    for name in ("phase2_clean_2160x1080.png", "phase2_noisy_2160x1080.png"):
        im = Image.open(out_dir / name)
        assert im.mode == "RGB" and im.size == (2160, 1080), f"Bad {name}: {im.mode} {im.size}"
        im.verify()

    verify_chinese_pdf(
        out_dir / "phase2_report_1page.pdf",
        1,
        ["Freescope 示波器测试报告", "测量项", "频率", "500.00 kHz", "峰峰值", "上升时间"],
    )
    verify_chinese_pdf(
        out_dir / "phase2_report_2page.pdf",
        2,
        ["Freescope 示波器测试报告", "附页", "中文复制验证", "电源纹波与信号完整性自动分析报告"],
    )
    print("Independent Phase 2 verification PASSED: Pillow pixel-exact PNG + pypdf & PyMuPDF selectable Chinese PDF (1-page & 2-page)!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
