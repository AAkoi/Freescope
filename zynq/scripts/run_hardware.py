#!/usr/bin/env python3
"""Volatile PS-only run using the board's documented D2XX bridge.

The command deliberately refuses a non-JTAG boot strap.  It never writes QSPI,
SD, FTDI EEPROM, eFuses, or a PL bitstream.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

FREESDR_ROOT = Path(r"G:\freesdr\freesdr-fw")
FREESDR_SCRIPTS = FREESDR_ROOT / "scripts"
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore


def boot_mode() -> int:
    link = Jtag()
    try:
        link.power_up_debug()
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def run_once(arm_build: Path, output: Path) -> None:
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
    command = [
        sys.executable,
        str(bridge),
        "--run",
        "--merge-output",
        "--timeout",
        "120",
        "--openocd",
        openocd,
        "--",
        "-s",
        scripts,
        "-f",
        target,
        "-c",
        "init; targets zynq.cpu0; halt; load_image "
        + str(ps_init).replace("\\", "/")
        + "; resume 0; sleep 8000; halt; load_image "
        + str(benchmark).replace("\\", "/")
        + "; resume 0x00100000; sleep 60000; halt; dump_image "
        + str((output / "results.bin")).replace("\\", "/")
        + " 0x00020000 4096; shutdown",
    ]
    log = output / "openocd.log"
    with log.open("w", encoding="utf-8") as stream:
        completed = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=False)
    if completed.returncode != 0 or not (output / "results.bin").exists():
        raise RuntimeError(f"OpenOCD run failed with exit code {completed.returncode}. See {log}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--arm-build", type=Path, default=Path("build/arm"))
    parser.add_argument("--output", type=Path, default=Path("build/hardware-run"))
    parser.add_argument("--repeats", type=int, default=2)
    args = parser.parse_args()
    try:
        for repeat in range(args.repeats):
            run_once(args.arm_build, args.output / f"run-{repeat + 1}")
            print(f"completed volatile run {repeat + 1}/{args.repeats}")
    except Exception as error:
        print(f"hardware run blocked: {error}", file=sys.stderr)
        print("No ELF or PL bitstream was downloaded and no persistent storage was touched.", file=sys.stderr)
        raise SystemExit(2)


if __name__ == "__main__":
    main()
