#!/usr/bin/env python3
"""Create factual C4 reports from the two raw hardware result blocks."""

from __future__ import annotations

import argparse
import json
import struct
from pathlib import Path

HEADER = struct.Struct("<22I")
PHASE = struct.Struct("<43I")
PHASE_NAMES = ("live_waveform", "menu_interact", "idle_clock")


def read_run(path: Path) -> tuple[tuple[int, ...], list[tuple[int, ...]]]:
    raw = path.read_bytes()
    if len(raw) < HEADER.size + len(PHASE_NAMES) * PHASE.size:
        raise SystemExit(f"{path}: C4 result block is short ({len(raw)} bytes)")
    header = HEADER.unpack_from(raw)
    phases = [PHASE.unpack_from(raw, HEADER.size + index * PHASE.size)
              for index in range(len(PHASE_NAMES))]
    if header[:3] != (0x344C5643, 1, 1):
        raise SystemExit(f"{path}: result is incomplete: {header!r}")
    return header, phases


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-1", type=Path, required=True)
    parser.add_argument("--run-2", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding="utf-8-sig"))
    first_header, first_phases = read_run(args.run_1)
    second_header, second_phases = read_run(args.run_2)
    if (first_header[:15] != second_header[:15] or first_header[20:] != second_header[20:]
            or first_header[3] != manifest["experiment_id"]):
        raise SystemExit("C4 repeat headers differ or do not match the build manifest")
    if first_header[4:9] != (2160, 1080, 333333343, 36, 3):
        raise SystemExit(f"unexpected C4 configuration: {first_header!r}")
    expected = [int(value, 16) for value in manifest["expected_phase_crc32"]]
    if any(a[1] != b[1] or a[1] != crc or a[2] != 1 or b[2] != 1
           for a, b, crc in zip(first_phases, second_phases, expected)):
        raise SystemExit("one or more phase CRC32 checks failed or differed across repeats")
    lines = [
        f"# {manifest['experiment_name']} 硬件结果",
        "",
        f"- ELF SHA-256 `{manifest['firmware_elf_sha256']}`，`.text` {manifest['text_bytes']} B，`.bss` {manifest['bss_bytes']} B。",
        "- 两次 volatile PS DDR 运行均通过三个阶段的 Host CRC32 比对。Headless DDR FPS 按帧处理时间计算，不代表实体显示刷新率。",
        "",
        "| Phase | Run | CRC32 | Mean µs | Min µs | Max µs | p95 µs | Headless DDR FPS | ≤16.67 ms | ≤33.33 ms | Allocations |",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    for name, a, b in zip(PHASE_NAMES, first_phases, second_phases):
        for run, phase in enumerate((a, b), 1):
            lines.append(f"| `{name}` | {run} | `0x{phase[1]:08x}` | {phase[39]} | {phase[40]} | {phase[41]} | {phase[42]} | {phase[11] / 1000:.2f} | {phase[12]}% | {phase[13]}% | {phase[14]} |")
    lines.extend([
        "",
        "| 阶段 | 统计项 | 平均 µs | 最小 µs | 最大 µs | P95 µs |",
        "|---|---|---:|---:|---:|---:|",
    ])
    for name, phase in zip(PHASE_NAMES, first_phases):
        for label, offset in (("update", 19), ("render", 23), ("copy", 27),
                              ("clean", 31), ("adc_sim", 35), ("total", 39)):
            values = phase[offset:offset + 4]
            lines.append(f"| `{name}` | `{label}` | {values[0]} | {values[1]} | {values[2]} | {values[3]} |")
    lines.extend([
        "",
        f"- FreeRTOS tick ISR {first_header[16]} 次，context switch {first_header[17]} 次，render/acquisition stack 使用 {first_header[18]}/{first_header[19]} B，heap 峰值 {first_header[15]}/{first_header[14]} B。",
        f"- steady-state heap allocation {first_header[13]}，结果状态 PASS。",
    ])
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
