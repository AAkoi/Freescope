#!/usr/bin/env python3
"""Run C3 images through the existing D2XX OpenOCD bridge using PS RAM only."""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

FREESDR_ROOT = Path(r"G:\freesdr\freesdr-fw")
FREESDR_SCRIPTS = FREESDR_ROOT / "scripts"
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore

RESULT_HEADER = struct.Struct("<14I")
RESULT_PHASE = struct.Struct("<39I")
RESULT_GLOBAL = struct.Struct("<18I")
HARDWARE_SNAPSHOT = struct.Struct("<13I")
GLOBAL_OFFSET = RESULT_HEADER.size + 3 * RESULT_PHASE.size
PERIPHERAL_OFFSET = GLOBAL_OFFSET + RESULT_GLOBAL.size
SNAPSHOT_OFFSET = PERIPHERAL_OFFSET + 16


def boot_mode() -> int:
    link = Jtag()
    try:
        link.dp_write(4, 0x50000020)
        link.power_up_debug()
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def read_results(path: Path, manifest: dict) -> tuple[tuple[int, ...], list[tuple[int, ...]], tuple[int, ...]]:
    raw = path.read_bytes()
    header = RESULT_HEADER.unpack_from(raw)
    (magic, version, status, pixel_format, width, height, timer_hz, total_frames,
     phase_count, execution_model, acquisition_load) = header[:11]
    expected_format = 1 if manifest["pixel_format"] == "RGB565" else 0
    expected_model = 1 if manifest["execution_model"] == "FreeRTOS" else 0
    if (magic, version, status) != (0x334C5643, 1, 1):
        raise RuntimeError(f"invalid/incomplete C3 result header: {header!r}")
    if ((pixel_format, width, height, timer_hz, total_frames, phase_count, execution_model,
         acquisition_load) != (expected_format, 2160, 1080, 333333343, 36, 3, expected_model,
                                manifest["acquisition_load"])):
        raise RuntimeError(f"unexpected C3 run configuration: {header!r}")

    phases = [RESULT_PHASE.unpack_from(raw, RESULT_HEADER.size + index * RESULT_PHASE.size)
              for index in range(3)]
    global_offset = RESULT_HEADER.size + 3 * RESULT_PHASE.size
    global_values = RESULT_GLOBAL.unpack_from(raw, global_offset)
    expected_crcs = [int(value, 16) for value in manifest["expected_phase_crc32"]]
    for index, (phase, expected_crc) in enumerate(zip(phases, expected_crcs)):
        if phase[0] != 12 or phase[3] != expected_crc or phase[4] != 1:
            raise RuntimeError(
                f"phase {index} failed host CRC verification: frames={phase[0]}, "
                f"crc=0x{phase[3]:08x}, expected=0x{expected_crc:08x}, pass={phase[4]}"
            )
    if phases[2][1] != 1 or phases[2][2] != 11:
        raise RuntimeError(f"idle phase did not produce 11 zero-flush frames: {phases[2]!r}")
    return header, phases, global_values


def run_once(archive: Path, output: Path, timeout_seconds: int,
             bridge_timeout_seconds: int) -> None:
    output.mkdir(parents=True, exist_ok=True)
    log = output / "openocd.log"
    mode = boot_mode()
    if mode & 0xF:
        log.write_text(f"BOOT_MODE 0xF800025C = 0x{mode:08x}\n", encoding="utf-8")
        raise RuntimeError(
            f"volatile RAM run refused because BOOT_MODE low nibble is nonzero: 0x{mode:08x}"
        )

    manifest_path = archive / "build-manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    benchmark = archive / "benchmark.elf"
    ps_init = archive / "ps_init.elf"
    if hashlib.sha256(benchmark.read_bytes()).hexdigest() != manifest["benchmark_elf_sha256"]:
        raise RuntimeError("benchmark.elf SHA-256 does not match its manifest")
    if hashlib.sha256(ps_init.read_bytes()).hexdigest() != manifest["ps_init_elf_sha256"]:
        raise RuntimeError("ps_init.elf SHA-256 does not match its manifest")

    openocd = r"G:\dowmload\openocd\bin\openocd.exe"
    scripts = r"G:\dowmload\openocd\openocd\scripts"
    bridge = FREESDR_SCRIPTS / "freesdr_d2xx_openocd.py"
    target = scripts + "/target/zynq_7000.cfg"
    results_path = output / "results.bin"
    teardown_path = output / "teardown-results.bin"
    results_path.unlink(missing_ok=True)
    teardown_path.unlink(missing_ok=True)

    bytes_per_pixel = 2 if manifest["pixel_format"] == "RGB565" else 4
    sample_address = (0x10000000 + manifest["sample_y"] * 2160 * bytes_per_pixel +
                      manifest["sample_x"] * bytes_per_pixel)
    sample_width = 16 if bytes_per_pixel == 2 else 32
    sample_expected = int(manifest["sample_pixel"], 16)
    main_address = int(manifest["main_address"], 16)
    if sample_expected == 0:
        raise RuntimeError("host reference sample is black")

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
        targets zynq.ahb
        write_memory 0x00020030 32 {{0 0 0 0}}
        targets zynq.cpu0
        bp {main_address:#x} 4 hw
        resume 0x00100000
        if {{[catch {{wait_halt 15000}} message]}} {{
            echo "FREESCOPE_STARTUP_BREAKPOINT_TIMEOUT: $message"
            halt
            targets zynq.cpu0
            set startup_timeout_pc [lindex [reg pc] 2]
            set startup_timeout_cpsr [lindex [reg cpsr] 2]
            set startup_timeout_sctlr [arm mrc 15 0 1 0 0]
            set startup_timeout_vbar [arm mrc 15 0 12 0 0]
            echo "FREESCOPE_STARTUP_TIMEOUT_STATE: PC=$startup_timeout_pc CPSR=$startup_timeout_cpsr SCTLR=$startup_timeout_sctlr VBAR=$startup_timeout_vbar"
            targets zynq.ahb
            echo "FREESCOPE_STARTUP_CODE: [read_memory 0x00100000 32 12]"
            echo "FREESCOPE_STARTUP_MARKER: [read_memory 0x00020030 32 4]"
            shutdown
        }}
        set startup_pc [lindex [reg pc] 2]
        set startup_cpsr [lindex [reg cpsr] 2]
        echo "FREESCOPE_STARTUP_ENTRY: PC=$startup_pc CPSR=$startup_cpsr SCTLR=[arm mrc 15 0 1 0 0]"
        if {{$startup_pc != {main_address:#x}}} {{
            error "CPU0 did not reach the C3 main entry"
        }}
        rbp {main_address:#x}
        resume $startup_pc
        set run_start_ms [clock milliseconds]
        set benchmark_halted 0
        while {{!$benchmark_halted && ([clock milliseconds] - $run_start_ms) < {timeout_ms}}} {{
            if {{![catch {{wait_halt 1000}}]}} {{
                set benchmark_halted 1
            }}
        }}
        if {{!$benchmark_halted}} {{
            set message "C3 benchmark did not halt within {timeout_ms} ms"
            echo "FREESCOPE_TIMEOUT: $message"
            halt
            targets zynq.cpu0
            set timeout_pc [lindex [reg pc] 2]
            set timeout_cpsr [lindex [reg cpsr] 2]
            set timeout_sctlr [arm mrc 15 0 1 0 0]
            set timeout_dfsr [arm mrc 15 0 5 0 0]
            set timeout_ifsr [arm mrc 15 0 5 0 1]
            set timeout_dfar [arm mrc 15 0 6 0 0]
            set timeout_ifar [arm mrc 15 0 6 0 2]
            set timeout_vbar [arm mrc 15 0 12 0 0]
            echo "FREESCOPE_TIMEOUT_STATE: PC=$timeout_pc CPSR=$timeout_cpsr SCTLR=$timeout_sctlr DFSR=$timeout_dfsr IFSR=$timeout_ifsr DFAR=$timeout_dfar IFAR=$timeout_ifar VBAR=$timeout_vbar"
        }}
        set result_pc [lindex [reg pc] 2]
        targets zynq.cpu0
        set debug_vbar [arm mrc 15 0 12 0 0]
        set debug_dacr [arm mrc 15 0 3 0 0]
        targets zynq.ahb
        set result_status [lindex [read_memory 0x00020008 32 1] 0]
        echo "FREESCOPE_RESULT_STATUS: $result_status"
        set debug_header [read_memory 0x00020000 32 14]
        set debug_markers [read_memory 0x00020030 32 4]
        echo "FREESCOPE_DEBUG_HEADER: $debug_header"
        echo "FREESCOPE_DEBUG_VBAR: $debug_vbar"
        echo "FREESCOPE_DEBUG_DACR: $debug_dacr"
        echo "FREESCOPE_DEBUG_MARKERS: $debug_markers"
        dump_image {{{results_path.as_posix()}}} 0x00020000 4096
        if {{$result_status != 1}} {{
            echo "FREESCOPE_INCOMPLETE"
            shutdown
        }} else {{
            if {{[lindex [read_memory $result_pc 32 1] 0] != 0xe1200070}} {{
                error "CPU0 did not stop at Breakpoint 1"
            }}
            set sample_value [lindex [read_memory {sample_address:#x} {sample_width} 1] 0]
            echo "FREESCOPE_FRAMEBUFFER_SAMPLE: {sample_address:#x} $sample_value {sample_expected:#x}"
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
            targets zynq.ahb
            if {{[lindex [read_memory $teardown_pc 32 1] 0] != 0xe1200071}} {{
                error "CPU0 did not stop at Breakpoint 2"
            }}
            echo "FREESCOPE_TEARDOWN_BREAKPOINT"
            dump_image {{{teardown_path.as_posix()}}} 0x00020000 4096
            if {{($final_sctlr & 0x1805) != 0 || ($final_actlr & 0x47) != 0}} {{
                error "cache/MMU/SCU teardown state is not disabled"
            }}
            if {{$sample_value != {sample_expected:#x}}} {{
                error "AHB-AP DDR sample differs from the LVGL host reference"
            }}
            shutdown
        }}
    """
    command = [
        sys.executable, str(bridge), "--run", "--merge-output", "--timeout",
        str(bridge_timeout_seconds), "--openocd", openocd, "--", "-s", scripts,
        "-f", target, "-c", commands,
    ]
    with log.open("w", encoding="utf-8") as stream:
        print(f"BOOT_MODE 0xF800025C = 0x{mode:08x}", file=stream, flush=True)
        completed = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=False)
    if completed.returncode != 0 or not results_path.exists() or not teardown_path.exists():
        raise RuntimeError(f"OpenOCD run did not complete both breakpoints (exit {completed.returncode})")

    log_text = log.read_text(encoding="utf-8", errors="replace")
    for marker in ("FREESCOPE_FRAMEBUFFER_SAMPLE:", "FREESCOPE_TEARDOWN_BREAKPOINT"):
        if marker not in log_text:
            raise RuntimeError(f"hardware log lacks required evidence marker {marker}")
    if "FREESCOPE_TIMEOUT:" in log_text or "FREESCOPE_TEARDOWN_TIMEOUT:" in log_text:
        raise RuntimeError(f"hardware run timed out: {log}")
    header, phases, _ = read_results(results_path, manifest)
    peripheral = struct.unpack_from("<4I", results_path.read_bytes(), PERIPHERAL_OFFSET)
    gic_dist_control, gic_cpu_control, private_timer_control, global_timer_control = peripheral
    if global_timer_control != 0:
        raise RuntimeError(f"global timer remained enabled at Breakpoint 1: {peripheral!r}")
    if manifest["execution_model"] == "FreeRTOS" and (gic_dist_control != 0 or
            gic_cpu_control != 0 or private_timer_control != 0):
        raise RuntimeError(f"FreeRTOS interrupts were active at Breakpoint 1: {peripheral!r}")
    snapshot = HARDWARE_SNAPSHOT.unpack_from(results_path.read_bytes(), SNAPSHOT_OFFSET)
    final_snapshot = HARDWARE_SNAPSHOT.unpack_from(teardown_path.read_bytes(), SNAPSHOT_OFFSET)
    sctlr, ttbr0, domain, actlr, scu, l2, auxiliary, tag_ram, data_ram = snapshot[:9]
    final_sctlr, final_actlr, final_scu, final_l2 = final_snapshot[9:13]
    if ((sctlr & 0x1805) != 0x1805 or (scu & 1) != 1 or l2 != 1 or
            domain != 0xffffffff or (ttbr0 & 0x3fff) != 0x5b or (actlr & 0x47) != 0x47 or
            (auxiliary & 0x72360000) != 0x72360000 or tag_ram != 0x111 or data_ram != 0x121):
        raise RuntimeError(f"active cache/MMU snapshot is unexpected: {snapshot!r}")
    if ((final_sctlr & 0x1805) != 0 or (final_actlr & 0x47) != 0 or
            (final_scu & 1) != 0 or final_l2 != 0):
        raise RuntimeError(f"final cache/MMU teardown snapshot is unexpected: {final_snapshot!r}")
    with log.open("a", encoding="utf-8") as stream:
        print(f"C3_RESULT_HEADER: {header!r}", file=stream)
        print(f"C3_PHASE_CRC32: {[f'0x{phase[3]:08x}' for phase in phases]}", file=stream)
        print(f"C3_PERIPHERAL_TEARDOWN: {peripheral!r}", file=stream)
        print(f"C3_ACTIVE_CACHE_SNAPSHOT: {snapshot!r}", file=stream)
        print(f"C3_FINAL_TEARDOWN_SNAPSHOT: {final_snapshot!r}", file=stream)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--repeats", type=int, choices=(2,), default=2)
    parser.add_argument("--timeout-seconds", type=int, default=240)
    parser.add_argument("--bridge-timeout-seconds", type=int, default=600)
    args = parser.parse_args()
    output = args.output if args.output is not None else args.archive
    for repeat in range(args.repeats):
        run_once(args.archive, output / f"run-{repeat + 1}", args.timeout_seconds,
                 args.bridge_timeout_seconds)
        print(f"completed volatile C3 run {repeat + 1}/{args.repeats}")

    parser_script = Path(__file__).with_name("parse_c3_results.py")
    manifest = args.archive / "build-manifest.json"
    report = output / "hardware-results.md"
    completed = subprocess.run([
        sys.executable, "-B", str(parser_script),
        "--run-1", str(output / "run-1" / "results.bin"),
        "--run-2", str(output / "run-2" / "results.bin"),
        "--manifest", str(manifest), "--output", str(report),
    ], check=False)
    if completed.returncode != 0:
        raise SystemExit(completed.returncode)


if __name__ == "__main__":
    main()
