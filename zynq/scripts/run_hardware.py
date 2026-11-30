#!/usr/bin/env python3
"""Volatile PS-only run using the board's documented D2XX bridge.

The command deliberately refuses a non-JTAG boot strap.  It never writes QSPI,
SD, FTDI EEPROM, eFuses, or a PL bitstream.
"""

from __future__ import annotations

import argparse
import struct
import subprocess
import sys
from pathlib import Path

from app_layout import SCENE_NAMES

FREESDR_ROOT = Path(r"G:\freesdr\freesdr-fw")
FREESDR_SCRIPTS = FREESDR_ROOT / "scripts"
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore

RESULT_HEADER = struct.Struct("<10I")
RESULT_SCENE = struct.Struct("<IIQQ22I")


def boot_mode() -> int:
    link = Jtag()
    try:
        link.power_up_debug()
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def run_once(arm_build: Path, output: Path, timeout_seconds: int) -> None:
    mode = boot_mode()
    if mode & 0xF:
        raise RuntimeError(
            f"volatile run blocked: BOOT_MODE register 0xF800025C = 0x{mode:08x}. "
            "The documented PS-only procedure requires a cold JTAG strap with low nibble 0. "
            "No ELF was downloaded."
        )
    openocd = r"G:\dowmload\openocd\bin\openocd.exe"
    scripts = r"G:\dowmload\openocd\openocd\scripts"
    bridge = FREESDR_SCRIPTS / "freesdr_d2xx_openocd.py"
    target = scripts + "/target/zynq_7000.cfg"
    ps_init = arm_build / "ps_init.elf"
    benchmark = arm_build / "benchmark.elf"
    output.mkdir(parents=True, exist_ok=True)
    results_path = output / "results.bin"
    results_path.unlink(missing_ok=True)
    timeout_ms = timeout_seconds * 1000
    commands = f"""
        init
        targets zynq.cpu0
        halt
        load_image {{{ps_init.as_posix()}}}
        resume 0
        sleep 8000
        halt
        set ps_init_result [read_memory 0x00020000 32 4]
        echo "FREESCOPE_PS_INIT: $ps_init_result"
        if {{[lindex $ps_init_result 0] != 0x5053494e ||
             [lindex $ps_init_result 1] != 0 || ([lindex $ps_init_result 2] & 0xf) != 0}} {{
            error "PS initialization did not succeed in JTAG boot mode"
        }}
        echo "FREESCOPE_BEFORE: DFSR=[arm mrc 15 0 5 0 0] IFSR=[arm mrc 15 0 5 0 1]"
        load_image {{{benchmark.as_posix()}}}
        resume 0x00100000
        if {{[catch {{wait_halt {timeout_ms}}} message]}} {{
            echo "FREESCOPE_TIMEOUT: $message"
            halt
        }}
        echo "FREESCOPE_AFTER: DFSR=[arm mrc 15 0 5 0 0] IFSR=[arm mrc 15 0 5 0 1]"
        echo "FREESCOPE_L2_CTRL: [read_memory 0xf8f02100 32 1]"
        echo "FREESCOPE_RESULT_STATUS: [read_memory 0x00020008 32 1]"
        dump_image {{{results_path.as_posix()}}} 0x00020000 4096
        shutdown
    """
    command = [
        sys.executable,
        str(bridge),
        "--run",
        "--merge-output",
        "--timeout",
        str(timeout_seconds + 60),
        "--openocd",
        openocd,
        "--",
        "-s",
        scripts,
        "-f",
        target,
        "-c",
        commands,
    ]
    log = output / "openocd.log"
    with log.open("w", encoding="utf-8") as stream:
        print(f"BOOT_MODE 0xF800025C = 0x{mode:08x}", file=stream, flush=True)
        completed = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=False)
    if completed.returncode != 0 or not results_path.exists():
        raise RuntimeError(f"OpenOCD run failed with exit code {completed.returncode}. See {log}")
    log_text = log.read_text(encoding="utf-8", errors="replace")
    if "FREESCOPE_TIMEOUT:" in log_text:
        raise RuntimeError(f"benchmark did not complete before the {timeout_ms // 1000}s timeout. See {log}")
    validate_results(results_path)


def validate_results(path: Path) -> None:
    raw = path.read_bytes()
    expected_size = RESULT_HEADER.size + RESULT_SCENE.size * len(SCENE_NAMES)
    if len(raw) < expected_size:
        raise RuntimeError(f"result block is too short: {len(raw)} bytes")
    header = RESULT_HEADER.unpack_from(raw)
    magic, version, status, pixel_format, width, height, timer_hz, frames, scene_count, _ps7_status = header
    if magic != 0x46534342 or version != 1:
        raise RuntimeError(f"invalid result header: {header!r}")
    if status != 1 or scene_count != len(SCENE_NAMES):
        raise RuntimeError(f"benchmark incomplete: status={status}, scenes={scene_count}")
    if pixel_format not in (0, 1) or width <= 0 or height <= 0 or timer_hz <= 0 or frames <= 0:
        raise RuntimeError(f"unexpected benchmark configuration: {header!r}")

    for index in range(scene_count):
        values = RESULT_SCENE.unpack_from(raw, RESULT_HEADER.size + index * RESULT_SCENE.size)
        scene_frames, crc_pass = values[0], values[-1]
        if scene_frames != frames or crc_pass != 1:
            raise RuntimeError(
                f"scene {SCENE_NAMES[index]} did not pass: frames={scene_frames}, crc_pass={crc_pass}"
            )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--arm-build", type=Path, default=Path("build/arm"))
    parser.add_argument("--output", type=Path, default=Path("build/hardware-run"))
    parser.add_argument("--repeats", type=int, default=2)
    parser.add_argument("--timeout-seconds", type=int, default=600)
    args = parser.parse_args()
    if args.timeout_seconds <= 0:
        parser.error("--timeout-seconds must be positive")
    try:
        for repeat in range(args.repeats):
            run_once(args.arm_build, args.output / f"run-{repeat + 1}", args.timeout_seconds)
            print(f"completed volatile run {repeat + 1}/{args.repeats}")
    except Exception as error:
        print(f"hardware run blocked: {error}", file=sys.stderr)
        print("No PL bitstream was downloaded and no persistent storage was touched.", file=sys.stderr)
        raise SystemExit(2)


if __name__ == "__main__":
    main()
