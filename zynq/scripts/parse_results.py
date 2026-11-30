#!/usr/bin/env python3
"""Parse the printf-free result block into a factual Markdown table."""

from __future__ import annotations

import argparse
import struct
from pathlib import Path
from statistics import pvariance

from app_layout import SCENE_NAMES

HEADER = struct.Struct("<10I")
SCENE = struct.Struct("<IIQQ22I")


def read_results(path: Path) -> tuple[tuple, list[tuple]]:
    raw = path.read_bytes()
    if len(raw) < HEADER.size + SCENE.size * len(SCENE_NAMES):
        raise SystemExit(f"{path}: result block is shorter than the defined structure")
    header = HEADER.unpack_from(raw)
    if header[:2] != (0x46534342, 1) or header[8] != len(SCENE_NAMES):
        raise SystemExit(f"{path}: invalid result header: {header!r}")
    scenes = [SCENE.unpack_from(raw, HEADER.size + i * SCENE.size) for i in range(header[8])]
    return header, scenes


def compare_runs(header: tuple, first: list[tuple], repeat: list[tuple]) -> list[str]:
    timer_hz = header[6]
    frame_count = sum(scene[0] for scene in first)
    lines = [
        "",
        "### Run 2 重复性",
        "",
        "逐场景比较用总 GTC 周期除以帧数。Δ 为 Run 2 减 Run 1，百分比以 Run 1 为基准。",
        "",
        "| 场景 | 渲染两跑均值（GTC tick/帧） | 渲染 Δ | flush 两跑均值（GTC tick/帧） | flush Δ | framebuffer 两跑均值（GTC tick/帧） | framebuffer Δ | headless FPS Run 1 / Run 2 | Run 2 CRC32 |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    changes = [[], [], []]
    for name, a, b in zip(SCENE_NAMES, first, repeat):
        row = [name]
        for index, totals in enumerate(((a[2], b[2]), (a[3], b[3]), (a[2] + a[3], b[2] + b[3]))):
            run_1, run_2 = (total / a[0] for total in totals)
            delta = (totals[1] - totals[0]) / a[0]
            relative_delta = 100 * delta / run_1
            changes[index].append((name, delta, relative_delta, pvariance((run_1, run_2))))
            row.extend((f"{(run_1 + run_2) / 2:,.2f}", f"{delta:+,.2f} ({relative_delta:+.5f}%)"))
        row.extend((f"{a[21] / 1000:.3f} / {b[21] / 1000:.3f}", f"`0x{b[22]:08x}` PASS"))
        lines.append("| " + " | ".join(row) + " |")

    lines.extend(("", "最大绝对差、最大相对差和最大总体方差按场景分别取最大值。总体方差只描述这两个运行均值的离散程度。", ""))
    for label, samples in zip(("渲染", "flush", "framebuffer"), changes):
        delta = max(samples, key=lambda value: abs(value[1]))
        relative = max(samples, key=lambda value: abs(value[2]))
        variance = max(samples, key=lambda value: value[3])
        lines.append(
            f"- {label} 的最大绝对差为 {abs(delta[1]):,.2f} tick/帧（`{delta[0]}`），"
            f"最大相对差 {abs(relative[2]):.5f}%（`{relative[0]}`），"
            f"最大总体方差 {variance[3]:,.2f} (tick/帧)²（`{variance[0]}`）。"
        )

    lines.extend((
        "", "下表对每次运行的全部帧加权汇总。计时覆盖渲染与 flush。场景结束后的 CRC 计算、PS 初始化和 JTAG 传输在该计时范围之外。", "",
        "| 运行 | 帧数 | 渲染均值（GTC tick/帧） | flush 均值（GTC tick/帧） | framebuffer 均值（ms/帧） | 渲染 FPS | headless framebuffer FPS |",
        "|---|---:|---:|---:|---:|---:|---:|",
    ))
    framebuffer_ms = []
    for index, scenes in enumerate((first, repeat), start=1):
        render_ticks = sum(scene[2] for scene in scenes)
        flush_ticks = sum(scene[3] for scene in scenes)
        total_ticks = render_ticks + flush_ticks
        frame_ms = 1000 * total_ticks / (timer_hz * frame_count)
        framebuffer_ms.append(frame_ms)
        lines.append(
            f"| Run {index} | {frame_count} | {render_ticks / frame_count:,.2f} | {flush_ticks / frame_count:,.2f} | "
            f"{frame_ms:.3f} | {timer_hz * frame_count / render_ticks:.3f} | "
            f"{timer_hz * frame_count / total_ticks:.3f} |"
        )
    first_ms, repeat_ms = framebuffer_ms
    delta_ms = repeat_ms - first_ms
    lines.extend((
        "",
        f"两次合计 240 帧的 framebuffer 均值为 {(first_ms + repeat_ms) / 2:.3f} ms/帧。"
        f"Run 2 比 Run 1 变化 {delta_ms:+.3f} ms/帧（{100 * delta_ms / first_ms:+.3f}%）。",
    ))
    return lines


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--repeat", type=Path, help="add a comparison with a second completed run")
    args = parser.parse_args()
    header, scenes = read_results(args.input)
    magic, version, status, pixel_format, width, height, timer_hz, frames, scene_count, ps7_status = header
    format_name = "RGB565" if pixel_format else "XRGB8888"
    lines = [
        "## 硬件结果",
        "",
        "`parse_results.py` 从 JTAG 回读的结果块生成下表。framebuffer FPS 为 headless 指标。",
        "",
        f"- {format_name}，{width}×{height}，每场景 {frames} 帧。",
        f"- 结果头 `magic=0x{magic:08x}`、`version={version}`、`status={status}`、`scene_count={scene_count}`、`ps7_init_status={ps7_status}`。",
        f"- 时间按固件使用的 GTC 频率 {timer_hz} Hz 换算。CPU 周期约为 GTC tick 的两倍。",
        "",
        "### Run 1 逐场景数据" if args.repeat else "### 逐场景数据",
        "",
        "| 场景 | 帧数 | 渲染均值/最小/最大/P95（GTC tick） | flush 均值（GTC tick） | framebuffer 均值/最小/最大/P95（GTC tick） | 渲染均值/最小/最大/P95（µs） | framebuffer 均值/最小/最大/P95（µs） | 渲染 FPS | headless framebuffer FPS | CRC32 | CRC 比对 | 堆字节 | 池字节 |",
        "|---|---:|---|---:|---|---|---|---:|---:|---:|---|---:|---:|",
    ]
    for name, values in zip(SCENE_NAMES, scenes):
        frame_count, _, _, flush_ticks = values[:4]
        mean_flush = f"{flush_ticks / frame_count:.2f}" if frame_count else "—"
        metrics = values[4:20]
        render_cycle_stats = "/".join(str(value) for value in metrics[0:4])
        framebuffer_cycle_stats = "/".join(str(value) for value in metrics[4:8])
        render_us_stats = "/".join(str(value) for value in metrics[8:12])
        framebuffer_us_stats = "/".join(str(value) for value in metrics[12:16])
        render_fps, framebuffer_fps, crc, heap_bytes, pool_bytes, crc_pass = values[20:26]
        lines.append(
            f"| {name} | {frame_count} | {render_cycle_stats} | {mean_flush} | {framebuffer_cycle_stats} | "
            f"{render_us_stats} | {framebuffer_us_stats} | {render_fps / 1000:.3f} | "
            f"{framebuffer_fps / 1000:.3f} | `0x{crc:08x}` | "
            f"{'PASS' if crc_pass else 'FAIL'} | {heap_bytes} | {pool_bytes} |"
        )
    if args.repeat:
        repeat_header, repeat_scenes = read_results(args.repeat)
        if header != repeat_header or status != 1 or frames == 0 or timer_hz == 0 or ps7_status != 0:
            raise SystemExit("repeat comparison requires matching, completed runs")
        for name, a, b in zip(SCENE_NAMES, scenes, repeat_scenes):
            if a[0] != frames or b[0] != frames or a[-1] != 1 or b[-1] != 1 or a[22] != b[22]:
                raise SystemExit(f"{name}: repeat comparison requires matching frames and passing CRCs")
        lines.extend(compare_runs(header, scenes, repeat_scenes))
    rendered = "\n".join(lines) + "\n"
    if args.output.name == "BENCHMARK.md" and args.output.exists():
        existing = args.output.read_text(encoding="utf-8")
        marker = "## 硬件结果"
        prefix = existing.split(marker, 1)[0] if marker in existing else existing.rstrip() + "\n\n"
        c2_marker = "\n## C2 实验对照与状态"
        c2_offset = existing.find(c2_marker)
        suffix = existing[c2_offset:] if c2_offset != -1 else ""
        args.output.write_text(prefix + rendered + suffix, encoding="utf-8")
    else:
        args.output.write_text(rendered, encoding="utf-8")


if __name__ == "__main__":
    main()
