#!/usr/bin/env python3
"""Parse the printf-free result block into a factual Markdown table."""

from __future__ import annotations

import argparse
import struct
from pathlib import Path

from app_layout import SCENE_NAMES

HEADER = struct.Struct("<10I")
SCENE = struct.Struct("<IIQQ22I")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    raw = args.input.read_bytes()
    if len(raw) < HEADER.size + SCENE.size * len(SCENE_NAMES):
        raise SystemExit("result block is shorter than the defined structure")
    header = HEADER.unpack_from(raw)
    magic, version, status, pixel_format, width, height, timer_hz, frames, scene_count, ps7_status = header
    if magic != 0x46534342 or version != 1 or scene_count != len(SCENE_NAMES):
        raise SystemExit(f"invalid result header: {header!r}")
    format_name = "RGB565" if pixel_format else "XRGB8888"
    lines = [
        "## 硬件结果",
        "",
        "此文件由 `parse_results.py` 从 JTAG 回读的固定结果块生成。",
        "",
        f"- 像素格式: {format_name}",
        f"- 分辨率: {width} x {height}",
        f"- 帧数/场景: {frames}",
        f"- GTC 频率: {timer_hz} Hz",
        f"- ps7_init 状态字段: {ps7_status}",
        f"- 结果状态字段: {status}",
        "",
        "| 场景 | 帧数 | 渲染均值/最小/最大/P95 周期 | framebuffer 均值/最小/最大/P95 周期 | 渲染均值/最小/最大/P95 us | framebuffer 均值/最小/最大/P95 us | 渲染 FPS | framebuffer FPS | CRC32 | CRC 比对 | 堆字节 | 池字节 |",
        "|---|---:|---|---|---|---|---:|---:|---:|---|---:|---:|",
    ]
    for index, name in enumerate(SCENE_NAMES):
        values = SCENE.unpack_from(raw, HEADER.size + index * SCENE.size)
        frame_count, _reserved, render_cycles, flush_cycles = values[:4]
        metrics = values[4:20]
        render_cycle_stats = "/".join(str(value) for value in metrics[0:4])
        framebuffer_cycle_stats = "/".join(str(value) for value in metrics[4:8])
        render_us_stats = "/".join(str(value) for value in metrics[8:12])
        framebuffer_us_stats = "/".join(str(value) for value in metrics[12:16])
        render_fps, framebuffer_fps, crc, heap_bytes, pool_bytes, crc_pass = values[20:26]
        lines.append(
            f"| {name} | {frame_count} | {render_cycle_stats} | {framebuffer_cycle_stats} | "
            f"{render_us_stats} | {framebuffer_us_stats} | {render_fps / 1000:.3f} | "
            f"{framebuffer_fps / 1000:.3f} | `0x{crc:08x}` | "
            f"{'PASS' if crc_pass else 'FAIL'} | {heap_bytes} | {pool_bytes} |"
        )
        _ = render_cycles, flush_cycles
    rendered = "\n".join(lines) + "\n"
    if args.output.name == "BENCHMARK.md" and args.output.exists():
        existing = args.output.read_text(encoding="utf-8")
        marker = "## 硬件结果"
        prefix = existing.split(marker, 1)[0] if marker in existing else existing.rstrip() + "\n\n"
        args.output.write_text(prefix + rendered, encoding="utf-8")
    else:
        args.output.write_text(rendered, encoding="utf-8")


if __name__ == "__main__":
    main()
