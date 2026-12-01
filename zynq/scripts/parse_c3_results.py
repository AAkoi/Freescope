#!/usr/bin/env python3
"""解析 C3 LVGL/FreeRTOS 结果块并比较两次易失性运行。"""

from __future__ import annotations

import argparse
import json
import struct
from pathlib import Path

HEADER = struct.Struct("<14I")
PHASE = struct.Struct("<39I")
GLOBAL = struct.Struct("<18I")
PHASE_NAMES = ("live_waveform", "menu_interact", "idle_clock")
RESULT_MAGIC = 0x334C5643
RESULT_VERSION = 1


def read_result(path: Path) -> tuple[tuple[int, ...], list[tuple[int, ...]], tuple[int, ...]]:
    raw = path.read_bytes()
    header = HEADER.unpack_from(raw)
    magic, version, status = header[:3]
    if magic != RESULT_MAGIC or version != RESULT_VERSION or status != 1:
        raise SystemExit(f"{path}: result header is invalid or incomplete: {header!r}")
    if header[8] != len(PHASE_NAMES):
        raise SystemExit(f"{path}: phase count is {header[8]}, expected {len(PHASE_NAMES)}")
    phase_start = HEADER.size
    phases = [PHASE.unpack_from(raw, phase_start + index * PHASE.size) for index in range(3)]
    global_start = phase_start + 3 * PHASE.size
    global_values = GLOBAL.unpack_from(raw, global_start)
    if len(raw) < global_start + GLOBAL.size:
        raise SystemExit(f"{path}: result block is short")
    return header, phases, global_values


def cycles_to_us(cycles: int, timer_hz: int) -> int:
    return (cycles * 1_000_000 + timer_hz // 2) // timer_hz


def phase_rows(phases: list[tuple[int, ...]], expected: list[int], timer_hz: int) -> list[dict[str, int]]:
    rows = []
    for name, values, expected_crc in zip(PHASE_NAMES, phases, expected):
        if values[4] != 1 or values[3] != expected_crc:
            raise SystemExit(f"{name}: host CRC mismatch, got 0x{values[3]:08x}, expected 0x{expected_crc:08x}")
        rows.append({
            "name": name,
            "frames": values[0],
            "active_frames": values[1],
            "zero_flush_frames": values[2],
            "crc32": values[3],
            "flush_calls": values[5],
            "dirty_pixels": values[6],
            "cache_lines": values[7],
            "update_us": tuple(cycles_to_us(values[index], timer_hz) for index in range(8, 12)),
            "render_us": tuple(cycles_to_us(values[index], timer_hz) for index in range(12, 16)),
            "copy_us": tuple(cycles_to_us(values[index], timer_hz) for index in range(16, 20)),
            "clean_us": tuple(cycles_to_us(values[index], timer_hz) for index in range(20, 24)),
            "total_us": tuple(cycles_to_us(values[index], timer_hz) for index in range(24, 28)),
            "headless_fps_milli": values[34],
            "within_60fps_pct": values[35],
            "within_30fps_pct": values[36],
            "lvgl_peak_bytes": values[37],
            "lvgl_frag_pct": values[38],
        })
    if rows[0]["active_frames"] != 12 or rows[1]["active_frames"] != 12:
        raise SystemExit("live and menu phases must have twelve active frames")
    if rows[2]["active_frames"] != 1 or rows[2]["zero_flush_frames"] != 11:
        raise SystemExit("idle phase must contain eleven zero-flush frames and one clock update")
    return rows


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-1", type=Path, required=True)
    parser.add_argument("--run-2", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding="utf-8-sig"))
    expected = [int(value, 16) for value in manifest["expected_phase_crc32"]]
    header_a, phases_a, global_a = read_result(args.run_1)
    header_b, phases_b, global_b = read_result(args.run_2)
    if header_a != header_b or header_a[3] != (1 if manifest["pixel_format"] == "RGB565" else 0):
        raise SystemExit("repeat result headers do not match the build manifest")
    if header_a[4:9] != (2160, 1080, 333333343, 36, 3):
        raise SystemExit(f"unexpected C3 workload configuration: {header_a!r}")
    rows_a = phase_rows(phases_a, expected, header_a[6])
    rows_b = phase_rows(phases_b, expected, header_b[6])
    if any(a["crc32"] != b["crc32"] for a, b in zip(rows_a, rows_b)):
        raise SystemExit("phase CRC32 values differ across the two hardware runs")

    lines = [
        "# C3 实板结果",
        "",
        f"- 实验 `{manifest['experiment_name']}`，像素格式 `{manifest['pixel_format']}`，运行方式 `{manifest['execution_model']}`。",
        f"- ELF SHA-256 `{manifest['benchmark_elf_sha256']}`。",
        f"- `.text` {manifest['text_bytes']} B，`.bss` {manifest['bss_bytes']} B。",
        "- 两次连续实板运行均通过 Host LVGL 参考 CRC32，阶段结果各 3/3 PASS。",
        "- headless framebuffer FPS 按物理 DDR 缓存清理完成时间换算，不表示物理显示刷新率。",
        "",
        "| 阶段 | 复跑 | update 均值/最小/最大/P95 (µs) | render 均值/最小/最大/P95 (µs) | copy 均值/最小/最大/P95 (µs) | clean 均值/最小/最大/P95 (µs) | 总帧均值/最小/最大/P95 (µs) | max-min 抖动 (µs) | flush 次数 | dirty 像素 | cache lines | headless DDR FPS | 60 FPS 预算内 | 30 FPS 预算内 | 零 flush 帧 | CRC32 | LVGL 峰值/碎片率 |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|---:|",
    ]
    for phase_a, phase_b in zip(rows_a, rows_b):
        for run, row in ((1, phase_a), (2, phase_b)):
            lines.append(
                f"| {row['name']} | {run} | {' / '.join(map(str, row['update_us']))} | "
                f"{' / '.join(map(str, row['render_us']))} | {' / '.join(map(str, row['copy_us']))} | "
                f"{' / '.join(map(str, row['clean_us']))} | {' / '.join(map(str, row['total_us']))} | "
                f"{row['total_us'][2] - row['total_us'][1]} | {row['flush_calls']} | {row['dirty_pixels']} | "
                f"{row['cache_lines']} | {row['headless_fps_milli'] / 1000:.3f} | "
                f"{row['within_60fps_pct']}% | {row['within_30fps_pct']}% | "
                f"{row['zero_flush_frames']} | `0x{row['crc32']:08x}` PASS | "
                f"{row['lvgl_peak_bytes']} B / {row['lvgl_frag_pct']}% |"
            )

    lines.extend((
        "",
        "## FreeRTOS 调度指标",
        "",
        "| 指标 | 复跑 1 | 复跑 2 |",
        "|---|---:|---:|",
    ))
    if manifest["execution_model"] == "FreeRTOS":
        def duration_pair(mean_cycles_index: int, max_cycles_index: int,
                          values: tuple[int, ...]) -> str:
            mean_us = values[mean_cycles_index] * 1_000_000 / header_a[6]
            max_us = values[max_cycles_index] * 1_000_000 / header_a[6]
            return f"{mean_us:.3f} / {max_us:.3f} µs"

        rows = (
            ("Tick ISR 次数", lambda values: str(values[0])),
            ("Tick ISR 均值/最大周期", lambda values: f"{values[1]} / {values[2]} GTC tick"),
            ("Tick ISR 均值/最大耗时", lambda values: duration_pair(1, 2, values)),
            ("任务通知次数", lambda values: str(values[4])),
            ("任务通知均值/最大周期", lambda values: f"{values[5]} / {values[6]} GTC tick"),
            ("任务通知均值/最大延迟", lambda values: duration_pair(5, 6, values)),
            ("上下文切换次数", lambda values: str(values[8])),
            ("上下文切换均值/最大周期", lambda values: f"{values[9]} / {values[10]} GTC tick"),
            ("上下文切换均值/最大耗时", lambda values: duration_pair(9, 10, values)),
            ("渲染任务栈剩余/已用", lambda values: f"{values[12]} / {values[13]} B"),
            ("采集任务栈剩余/已用", lambda values: f"{values[14]} / {values[15]} B"),
            ("FreeRTOS heap 总量/峰值占用", lambda values: f"{values[16]} / {values[17]} B"),
        )
        for label, render in rows:
            lines.append(f"| {label} | {render(global_a)} | {render(global_b)} |")
    else:
        lines.append("| FreeRTOS 指标 | 不适用 | 不适用 |")

    lines.extend((
        "",
        "## 两次复跑差异",
        "",
        "| 阶段 | 复跑 1 总帧均值 (µs) | 复跑 2 总帧均值 (µs) | 复跑 2 - 复跑 1 (µs) | 变化率 | 复跑 1/2 最大总帧时间 (µs) |",
        "|---|---:|---:|---:|---:|---:|",
    ))
    for first, second in zip(rows_a, rows_b):
        delta = second["total_us"][0] - first["total_us"][0]
        relative = (100.0 * delta / first["total_us"][0]) if first["total_us"][0] else 0.0
        lines.append(
        f"| {first['name']} | {first['total_us'][0]} | {second['total_us'][0]} | "
        f"{delta:+d} | {relative:+.3f}% | {first['total_us'][2]} / {second['total_us'][2]} |"
        )

    args.output.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
