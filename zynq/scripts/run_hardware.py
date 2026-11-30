#!/usr/bin/env python3
"""Volatile PS-only run using the board's documented D2XX bridge.

The command deliberately refuses a non-JTAG boot strap.  It never writes QSPI,
SD, FTDI EEPROM, eFuses, or a PL bitstream.
"""

from __future__ import annotations

import argparse
import hashlib
import json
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
HARDWARE_SNAPSHOT = struct.Struct("<13I")
HARDWARE_SNAPSHOT_OFFSET = RESULT_HEADER.size + RESULT_SCENE.size * len(SCENE_NAMES)


def boot_mode() -> int:
    link = Jtag()
    try:
        # Clear the JTAG-DP sticky transfer error from any prior session.
        link.dp_write(4, 0x50000020)
        link.power_up_debug()
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def run_once(arm_build: Path, output: Path, timeout_seconds: int) -> None:
    output.mkdir(parents=True, exist_ok=True)
    log = output / "openocd.log"
    try:
        mode = boot_mode()
    except Exception as error:
        log.write_text(f"BOOT_MODE read failed before download: {error}\n", encoding="utf-8")
        raise
    if mode & 0xF:
        log.write_text(f"BOOT_MODE 0xF800025C = 0x{mode:08x}\n", encoding="utf-8")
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
    manifest_path = arm_build / "build-manifest.json"
    if not manifest_path.exists():
        raise RuntimeError(f"build manifest not found: {manifest_path}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    for image, key in ((ps_init, "ps_init_elf"), (benchmark, "benchmark_elf")):
        if hashlib.sha256(image.read_bytes()).hexdigest() != manifest.get(key):
            raise RuntimeError(f"ELF SHA-256 does not match build manifest: {image}")
    cache_mode = manifest.get("cache_mode", "Legacy")
    expected_mmu = 0 if cache_mode == "Legacy" else 1
    expected_l2 = 1 if cache_mode == "MMU-L1-L2" else 0
    abort_addresses = {int(address, 16) for address in manifest.get("abort_handlers", {}).values()}
    abort_breakpoints = "\n".join(f"bp {address:#x} 4 hw" for address in sorted(abort_addresses))
    results_path = output / "results.bin"
    teardown_path = output / "teardown-results.bin"
    results_path.unlink(missing_ok=True)
    teardown_path.unlink(missing_ok=True)
    timeout_ms = timeout_seconds * 1000
    commands = f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.ahb
        set mode [lindex [read_memory 0xf800025c 32 1] 0]
        if {{($mode & 0xf) != 0}} {{ error "PS RAM download requires JTAG boot mode" }}
        targets zynq.cpu0
        halt
        set old_sctlr [arm mrc 15 0 1 0 0]
        if {{($old_sctlr & 1) != 0}} {{
            arm mcr 15 0 1 0 0 [expr {{$old_sctlr & ~0x1805}}]
        }}
        targets zynq.ahb
        write_memory 0x00020000 32 {{0 0 0 0}}
        load_image {{{ps_init.as_posix()}}}
        targets zynq.cpu0
        resume 0
        wait_halt 15000
        targets zynq.ahb
        set ps_init_result [read_memory 0x00020000 32 4]
        echo "FREESCOPE_PS_INIT: $ps_init_result"
        if {{[lindex $ps_init_result 0] != 0x5053494e ||
             [lindex $ps_init_result 1] != 0 || ([lindex $ps_init_result 2] & 0xf) != 0}} {{
            error "PS initialization did not succeed in JTAG boot mode"
        }}
        load_image {{{benchmark.as_posix()}}}
        targets zynq.cpu0
        echo "FREESCOPE_BEFORE: DFSR=[arm mrc 15 0 5 0 0] IFSR=[arm mrc 15 0 5 0 1]"
        {abort_breakpoints}
        resume 0x00100000
        if {{[catch {{wait_halt {timeout_ms}}} message]}} {{
            echo "FREESCOPE_TIMEOUT: $message"
            halt
        }}
        echo "FREESCOPE_AFTER: DFSR=[arm mrc 15 0 5 0 0] IFSR=[arm mrc 15 0 5 0 1]"
        set sctlr [arm mrc 15 0 1 0 0]
        set ttbr0 [arm mrc 15 0 2 0 0]
        set domain_access [arm mrc 15 0 3 0 0]
        set result_pc [lindex [reg pc] 2]
        echo "FREESCOPE_SCTLR: $sctlr"
        echo "FREESCOPE_TTBR0: $ttbr0"
        echo "FREESCOPE_DOMAIN_ACCESS: $domain_access"
        targets zynq.ahb
        set result_status [lindex [read_memory 0x00020008 32 1] 0]
        echo "FREESCOPE_RESULT_STATUS: $result_status"
        dump_image {{{results_path.as_posix()}}} 0x00020000 4096
        if {{$result_status != 1}} {{
            echo "FREESCOPE_INCOMPLETE"
            shutdown
        }} else {{
            if {{[lindex [read_memory $result_pc 32 1] 0] != 0xe1200070}} {{
                error "CPU0 did not halt at the result breakpoint"
            }}
            set pixel_word [lindex [read_memory 0x0002000c 32 1] 0]
            if {{$pixel_word == 0}} {{
                set sample_address [expr {{0x10000000 + 1079 * 8640 + 2159 * 4}}]
                set sample_expected 0x00070c12
                set sample_width 32
            }} else {{
                set sample_address [expr {{0x10000000 + 1079 * 4320 + 2159 * 2}}]
                set sample_expected 0x0062
                set sample_width 16
            }}
            set sample_word [read_memory $sample_address $sample_width 1]
            set sample_value [lindex $sample_word 0]
            echo "FREESCOPE_FRAMEBUFFER_SAMPLE: $sample_address $sample_value $sample_expected"
            targets zynq.cpu0
            resume [expr {{$result_pc + 4}}]
            if {{[catch {{wait_halt 10000}} message]}} {{
                echo "FREESCOPE_TEARDOWN_TIMEOUT: $message"
                halt
                error "cache/MMU teardown breakpoint was not reached"
            }}
            set teardown_pc [lindex [reg pc] 2]
            set final_sctlr [arm mrc 15 0 1 0 0]
            set final_actlr [arm mrc 15 0 1 0 1]
            echo "FREESCOPE_TEARDOWN_SCTLR: $final_sctlr"
            echo "FREESCOPE_TEARDOWN_ACTLR: $final_actlr"
            targets zynq.ahb
            if {{[lindex [read_memory $teardown_pc 32 1] 0] != 0xe1200071}} {{
                error "CPU0 did not halt at the teardown breakpoint"
            }}
            echo "FREESCOPE_TEARDOWN_BREAKPOINT"
            dump_image {{{teardown_path.as_posix()}}} 0x00020000 4096
            if {{($final_sctlr & 0x1805) != 0 || ($final_actlr & 0x47) != 0}} {{
                error "cache/MMU/SCU teardown state is not disabled"
            }}
            if {{$sample_value != $sample_expected}} {{
                error "OpenOCD physical DDR framebuffer sample did not match"
            }}
            shutdown
        }}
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
    with log.open("w", encoding="utf-8") as stream:
        print(f"BOOT_MODE 0xF800025C = 0x{mode:08x}", file=stream, flush=True)
        completed = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=False)
    if completed.returncode != 0 or not results_path.exists():
        raise RuntimeError(f"OpenOCD run failed with exit code {completed.returncode}. See {log}")
    log_text = log.read_text(encoding="utf-8", errors="replace")
    if "FREESCOPE_TIMEOUT:" in log_text:
        raise RuntimeError(f"benchmark did not complete before the {timeout_ms // 1000}s timeout. See {log}")
    validate_results(results_path, manifest)
    if "FREESCOPE_FRAMEBUFFER_SAMPLE:" not in log_text:
        raise RuntimeError(f"physical DDR framebuffer readback was not recorded. See {log}")
    if "FREESCOPE_TEARDOWN_BREAKPOINT" not in log_text:
        raise RuntimeError(f"cache/MMU teardown breakpoint was not recorded. See {log}")
    if not teardown_path.exists():
        raise RuntimeError(f"teardown snapshot was not dumped. See {log}")

    initial_snapshot = HARDWARE_SNAPSHOT.unpack_from(
        results_path.read_bytes(), HARDWARE_SNAPSHOT_OFFSET
    )
    final_snapshot = HARDWARE_SNAPSHOT.unpack_from(
        teardown_path.read_bytes(), HARDWARE_SNAPSHOT_OFFSET
    )
    (snapshot_sctlr, snapshot_ttbr0, snapshot_domain, snapshot_actlr, snapshot_scu,
     snapshot_l2, snapshot_aux, snapshot_tag, snapshot_data, _, _, _, _) = initial_snapshot
    final_sctlr, final_actlr, final_scu, final_l2 = final_snapshot[9:13]
    if ((snapshot_sctlr & 0x1805) != (0x1804 | expected_mmu)
            or (snapshot_scu & 1) != expected_mmu
            or snapshot_l2 != expected_l2):
        raise RuntimeError(f"hardware snapshot did not match the active cache mode: {initial_snapshot!r}")
    if expected_mmu and (snapshot_domain != 0xFFFFFFFF or (snapshot_ttbr0 & 0x3FFF) != 0x5B
                         or (snapshot_actlr & 0x41) != 0x41):
        raise RuntimeError(f"hardware snapshot did not match the MMU/SCU setup: {initial_snapshot!r}")
    if expected_l2 and ((snapshot_aux & 0x72360000) != 0x72360000 or (snapshot_actlr & 6) != 6
                        or snapshot_tag != 0x111 or snapshot_data != 0x121):
        raise RuntimeError(f"hardware snapshot did not match the PL310 setup: {initial_snapshot!r}")
    if ((final_sctlr & 0x1805) != 0 or (final_actlr & 0x47) != 0
            or (final_scu & 1) != 0 or final_l2 != 0):
        raise RuntimeError(f"hardware snapshot did not confirm clean teardown: {final_snapshot!r}")

    snapshot_lines = (
        ("FREESCOPE_SNAPSHOT_SCTLR", snapshot_sctlr),
        ("FREESCOPE_SNAPSHOT_TTBR0", snapshot_ttbr0),
        ("FREESCOPE_SNAPSHOT_DOMAIN_ACCESS", snapshot_domain),
        ("FREESCOPE_SNAPSHOT_ACTLR", snapshot_actlr),
        ("FREESCOPE_SNAPSHOT_SCU_CTRL", snapshot_scu),
        ("FREESCOPE_L2_CTRL", snapshot_l2),
        ("FREESCOPE_L2_AUX", snapshot_aux),
        ("FREESCOPE_L2_TAG_RAM", snapshot_tag),
        ("FREESCOPE_L2_DATA_RAM", snapshot_data),
        ("FREESCOPE_TEARDOWN_SCTLR_SNAPSHOT", final_sctlr),
        ("FREESCOPE_TEARDOWN_ACTLR_SNAPSHOT", final_actlr),
        ("FREESCOPE_TEARDOWN_SCU_CTRL", final_scu),
        ("FREESCOPE_TEARDOWN_L2_CTRL", final_l2),
    )
    with log.open("a", encoding="utf-8") as stream:
        for name, value in snapshot_lines:
            print(f"{name}: 0x{value:08x}", file=stream)


def validate_results(path: Path, manifest: dict) -> None:
    raw = path.read_bytes()
    expected_size = RESULT_HEADER.size + RESULT_SCENE.size * len(SCENE_NAMES)
    if len(raw) < expected_size:
        raise RuntimeError(f"result block is too short: {len(raw)} bytes")
    header = RESULT_HEADER.unpack_from(raw)
    magic, version, status, pixel_format, width, height, timer_hz, frames, scene_count, ps7_status = header
    if magic != 0x46534342 or version != 1:
        raise RuntimeError(f"invalid result header: {header!r}")
    if status != 1 or scene_count != len(SCENE_NAMES):
        raise RuntimeError(f"benchmark incomplete: status={status}, scenes={scene_count}")
    expected_format = 1 if manifest["pixel_format"] == "RGB565" else 0
    if (pixel_format != expected_format or (width, height) != (2160, 1080)
            or timer_hz <= 0 or frames != manifest["frames"] or ps7_status != 0):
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
    parser.add_argument("--output", type=Path, default=Path("build/hardware-current"))
    parser.add_argument("--repeats", type=int, default=2)
    parser.add_argument("--timeout-seconds", type=int, default=180)
    args = parser.parse_args()
    if args.repeats <= 0:
        parser.error("--repeats must be positive")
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
