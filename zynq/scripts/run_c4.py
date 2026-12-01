#!/usr/bin/env python3
"""Run one C4 image in volatile Zynq PS DDR and verify both teardown breakpoints."""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

FREESDR_SCRIPTS = Path(r"G:\freesdr\freesdr-fw\scripts")
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore
from freesdr_native_jtag import elf32_load_segments  # type: ignore

RESULT = struct.Struct("<22I")
PHASE = struct.Struct("<43I")
SNAPSHOT = struct.Struct("<13I")
PHASE_OFFSET = RESULT.size
SNAPSHOT_ADDRESS = 0x00020400
RESULT_ADDRESS = 0x00020000
FRAMEBUFFER_ADDRESS = 0x10000000
FRAMEBUFFER_BYTES = 4_665_600
FIRMWARE_ADDRESS = 0x00100000
RLE_ADDRESS = 0x11000000
RLE_HEADER = struct.Struct("<4I")


def boot_mode() -> int:
    link = Jtag()
    try:
        link.dp_write(4, 0x50000020)
        link.power_up_debug()
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def check_halted_ram_access(link: Jtag) -> None:
    link.power_up_debug()
    if link.mem_read(0xF800025C) & 15:
        raise RuntimeError("volatile PS RAM transfer requires JTAG boot mode")
    if link.mem_read(0xF889C088) & 3 != 1:
        raise RuntimeError("volatile PS RAM transfer requires CPU0 halted")
    if link.mem_read(0xF889D088) & 3 != 1:
        raise RuntimeError("volatile PS RAM transfer requires CPU1 halted")


def png_chunk(kind: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def write_rgb565_png(raw_path: Path, png_path: Path, width: int, height: int) -> None:
    raw = raw_path.read_bytes()
    if len(raw) != width * height * 2:
        raise RuntimeError(f"{raw_path} has {len(raw)} bytes, expected {width * height * 2}")
    pixels = memoryview(raw).cast("H")
    scanlines = bytearray()
    for y in range(height):
        scanlines.append(0)
        row = y * width
        for pixel in pixels[row:row + width]:
            red = (pixel >> 11) & 0x1F
            green = (pixel >> 5) & 0x3F
            blue = pixel & 0x1F
            scanlines.extend(((red << 3) | (red >> 2), (green << 2) | (green >> 4),
                              (blue << 3) | (blue >> 2)))
    header = struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0)
    content = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
    content += png_chunk(b"IDAT", zlib.compress(scanlines, 6)) + png_chunk(b"IEND", b"")
    png_path.parent.mkdir(parents=True, exist_ok=True)
    png_path.write_bytes(content)


def run_once(archive: Path, output: Path, timeout_seconds: int,
             bridge_timeout_seconds: int, dump_framebuffer: Path | None,
             native_dump: bool = False, ps_initialized: bool = False) -> None:
    output.mkdir(parents=True, exist_ok=True)
    log = output / "openocd.log"
    mode = boot_mode()
    if mode & 0xF:
        log.write_text(f"BOOT_MODE 0xF800025C = 0x{mode:08x}\n", encoding="utf-8")
        raise RuntimeError(f"volatile PS RAM run refused for BOOT_MODE 0x{mode:08x}")
    manifest = json.loads((archive / "build-manifest.json").read_text(encoding="utf-8-sig"))
    firmware = archive / "c4_firmware.bin"
    ps_init = archive / "ps_init.elf"
    for path, key in ((firmware, "firmware_bin_sha256"), (ps_init, "ps_init_elf_sha256")):
        if hashlib.sha256(path.read_bytes()).hexdigest() != manifest[key]:
            raise RuntimeError(f"{path.name} SHA-256 does not match its manifest")

    openocd = r"G:\dowmload\openocd\bin\openocd.exe"
    scripts = r"G:\dowmload\openocd\openocd\scripts"
    bridge = FREESDR_SCRIPTS / "freesdr_d2xx_openocd.py"
    results_path = output / "results.bin"
    snapshot_path = output / "snapshot.bin"
    teardown_path = output / "teardown-results.bin"
    for path in (results_path, snapshot_path, teardown_path):
        path.unlink(missing_ok=True)
    sample_address = FRAMEBUFFER_ADDRESS + (manifest["sample_y"] * manifest["width"] +
                                              manifest["sample_x"]) * 2
    main_address = int(manifest["main_address"], 16)
    timeout_ms = timeout_seconds * 1000
    framebuffer_dump = ""
    rle_elapsed_ms = None
    encoded_dump = output / "framebuffer.rle"
    if dump_framebuffer is not None:
        encoded_dump.unlink(missing_ok=True)
    if dump_framebuffer is not None and not native_dump:
        framebuffer_dump = f'''
        set rle_header [read_memory 0x11000000 32 4]
        if {{[lindex $rle_header 0] != 0x3443524c || [lindex $rle_header 1] != {FRAMEBUFFER_BYTES}}} {{ error "invalid C4 RLE framebuffer header" }}
        set payload_size [lindex $rle_header 2]
        if {{$payload_size <= 0 || $payload_size > {FRAMEBUFFER_BYTES * 2} || ($payload_size % 4) != 0}} {{ error "invalid C4 RLE payload length" }}
        set rle_size [expr {{16 + [lindex $rle_header 2]}}]
        set rle_start [clock milliseconds]
        dump_image {{{encoded_dump.as_posix()}}} 0x11000000 $rle_size
        echo "C4_RLE: bytes=$rle_size elapsed_ms=[expr {{[clock milliseconds] - $rle_start}}]"
        '''
    connect_commands = """
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.ahb
        set mode [lindex [read_memory 0xf800025c 32 1] 0]
        if {($mode & 0xf) != 0} { error "PS RAM download requires JTAG boot mode" }
    """
    halt_commands = connect_commands + """
        targets zynq.cpu0
        cortex_a dbginit
        halt
    """
    init_commands = connect_commands + """
        targets zynq.cpu0
        halt
        reg cpsr 0x000001d3
        set old_sctlr [arm mrc 15 0 1 0 0]
        arm mcr 15 0 1 0 0 [expr {$old_sctlr & ~0x1805}]
        arm mcr 15 0 12 0 0 0
        resume 0
        if {[catch {wait_halt 15000} message]} {
            echo "C4_PS_INIT_TIMEOUT: $message"
            halt
            targets zynq.cpu0
            echo "C4_PS_INIT_STATE: PC=[lindex [reg pc] 2] CPSR=[lindex [reg cpsr] 2] SCTLR=[arm mrc 15 0 1 0 0]"
            targets zynq.ahb
            echo "C4_PS_INIT_RESULT: [read_memory 0x00020000 32 4]"
            error "PS init did not reach its breakpoint"
        }
        targets zynq.ahb
        set ps_init_result [read_memory 0x00020000 32 4]
        echo "C4_PS_INIT: $ps_init_result"
        if {[lindex $ps_init_result 0] != 0x5053494e || [lindex $ps_init_result 1] != 0 || ([lindex $ps_init_result 2] & 0xf) != 0} { error "PS init failed or boot mode changed" }
    """
    run_commands = f"""
        targets zynq.cpu0
        reg cpsr 0x000001d3
        bp {main_address:#x} 4 hw
        resume 0x00100000
        if {{[catch {{wait_halt 15000}} message]}} {{
            echo "C4_STARTUP_TIMEOUT: $message"
            halt
            targets zynq.cpu0
            echo "C4_STARTUP_STATE: PC=[lindex [reg pc] 2] CPSR=[lindex [reg cpsr] 2] SCTLR=[arm mrc 15 0 1 0 0] VBAR=[arm mrc 15 0 12 0 0]"
            targets zynq.ahb
            echo "C4_VECTOR_WORDS: [read_memory 0x00100000 32 8]"
            echo "C4_STARTUP_MARKER: [read_memory 0x00020030 32 1]"
            error "C4 startup did not reach main"
        }}
        set entry_pc [lindex [reg pc] 2]
        if {{$entry_pc != {main_address:#x}}} {{ error "C4 main entry was not reached" }}
        rbp {main_address:#x}
        resume $entry_pc
        set started [clock milliseconds]
        set halted 0
        while {{!$halted && ([clock milliseconds] - $started) < {timeout_ms}}} {{
            if {{![catch {{wait_halt 1000}}]}} {{ set halted 1 }}
        }}
        if {{!$halted}} {{ halt; error "C4 benchmark timed out before Breakpoint 1" }}
        set result_pc [lindex [reg pc] 2]
        targets zynq.ahb
        if {{[lindex [read_memory $result_pc 32 1] 0] != 0xe1200070}} {{ error "Breakpoint 1 instruction mismatch" }}
        set result_status [lindex [read_memory 0x00020008 32 1] 0]
        set sample_value [lindex [read_memory {sample_address:#x} 16 1] 0]
        echo "C4_B1: status=$result_status sample=$sample_value expected={int(manifest['sample_pixel'],16):#x} pc=$result_pc"
        dump_image {{{results_path.as_posix()}}} {RESULT_ADDRESS:#x} 4096
        dump_image {{{snapshot_path.as_posix()}}} {SNAPSHOT_ADDRESS:#x} {SNAPSHOT.size}
        if {{$sample_value != {int(manifest['sample_pixel'],16):#x}}} {{ error "AHB-AP DDR sample mismatch" }}
        {framebuffer_dump}
    """
    teardown_commands = f"""
        targets zynq.cpu0
        resume [expr {{$result_pc + 4}}]
        wait_halt 10000
        set teardown_pc [lindex [reg pc] 2]
        targets zynq.ahb
        if {{[lindex [read_memory $teardown_pc 32 1] 0] != 0xe1200071}} {{ error "Breakpoint 2 instruction mismatch" }}
        dump_image {{{teardown_path.as_posix()}}} {SNAPSHOT_ADDRESS:#x} {SNAPSHOT.size}
        echo "C4_B2: complete"
    """
    command = [sys.executable, str(bridge), "--run", "--merge-output", "--timeout",
               str(bridge_timeout_seconds), "--openocd", openocd, "--", "-s", scripts,
               "-f", scripts + "/target/zynq_7000.cfg", "-c"]
    with log.open("w", encoding="utf-8") as stream:
        def run_openocd(commands: str) -> None:
            completed = subprocess.run(command + [commands + "\nshutdown"], stdout=stream,
                                       stderr=subprocess.STDOUT, check=False)
            if completed.returncode:
                raise RuntimeError(f"C4 OpenOCD failed, exit={completed.returncode}, see {log}")

        print(f"BOOT_MODE 0xF800025C = 0x{mode:08x}", file=stream, flush=True)
        run_openocd(halt_commands)
        if not ps_initialized:
            _, segments = elf32_load_segments(ps_init)
            link = Jtag()
            try:
                check_halted_ram_access(link)
                link.write_block(RESULT_ADDRESS, bytes(16))
                for address, segment in segments:
                    padded = segment + bytes(-len(segment) % 4)
                    if address + len(padded) > RESULT_ADDRESS:
                        raise RuntimeError("PS initialization image does not fit in OCM")
                    link.write_block(address, padded)
                    if link.read_block(address, len(padded)) != padded:
                        raise RuntimeError("PS initialization image OCM readback mismatch")
            finally:
                link.close()
            run_openocd(init_commands)
        firmware_bytes = firmware.read_bytes()
        link = Jtag()
        try:
            check_halted_ram_access(link)
            if ps_initialized:
                if (link.mem_read(0xF800010C) & 7 != 7
                        or link.mem_read(0xF8006054) & 7 != 1):
                    raise RuntimeError("PS PLLs and DDR controller are not initialized")
                print("C4_PS_INIT: using initialized PS DDR", file=stream, flush=True)
            elif link.mem_read(RESULT_ADDRESS) != 0x5053494E:
                raise RuntimeError("PS init completion marker is missing")
            load_start = time.monotonic()
            link.write_block(0x00020030, bytes(16))
            link.write_block(FIRMWARE_ADDRESS, firmware_bytes + bytes(-len(firmware_bytes) % 4))
            print(f"C4_NATIVE_LOAD: bytes={len(firmware_bytes)} "
                  f"elapsed_ms={round((time.monotonic() - load_start) * 1000)}",
                  file=stream, flush=True)
        finally:
            link.close()
        if dump_framebuffer is not None and native_dump:
            run_openocd(connect_commands + run_commands)
            link = Jtag()
            try:
                check_halted_ram_access(link)
                started = time.monotonic()
                rle_header = link.read_block(RLE_ADDRESS, RLE_HEADER.size)
                magic, raw_bytes, payload_bytes, _ = RLE_HEADER.unpack(rle_header)
                if (magic != 0x3443524C or raw_bytes != FRAMEBUFFER_BYTES
                        or not 0 < payload_bytes <= raw_bytes * 2 or payload_bytes % 4):
                    raise RuntimeError("invalid C4 RLE framebuffer header")
                encoded = link.read_block(RLE_ADDRESS, RLE_HEADER.size + payload_bytes)
                if encoded[:RLE_HEADER.size] != rle_header:
                    raise RuntimeError("C4 RLE header changed during readback")
                rle_elapsed_ms = round((time.monotonic() - started) * 1000)
                encoded_dump.write_bytes(encoded)
                print(f"C4_RLE: bytes={len(encoded)} elapsed_ms={rle_elapsed_ms}",
                      file=stream, flush=True)
            finally:
                link.close()
                run_openocd(connect_commands + """
                    targets zynq.cpu0
                    halt
                    set result_pc [lindex [reg pc] 2]
                """ + teardown_commands)
        else:
            run_openocd(connect_commands + run_commands + teardown_commands)
    if not all(path.exists() for path in (results_path, snapshot_path, teardown_path)):
        raise RuntimeError(f"C4 run did not complete both breakpoints, see {log}")
    log_text = log.read_text(encoding="utf-8", errors="replace")
    if "C4_B2: complete" not in log_text:
        raise RuntimeError("C4 log lacks Breakpoint 2 evidence")
    raw = results_path.read_bytes()
    header = RESULT.unpack_from(raw)
    if header[0:3] != (0x344C5643, 1, 1):
        raise RuntimeError(f"invalid/incomplete C4 result header: {header!r}")
    if header[3] != manifest["experiment_id"] or header[4:9] != (2160, 1080, 333333343, 36, 3):
        raise RuntimeError(f"unexpected C4 run configuration: {header!r}")
    expected = [int(value, 16) for value in manifest["expected_phase_crc32"]]
    phases = [PHASE.unpack_from(raw, PHASE_OFFSET + index * PHASE.size) for index in range(3)]
    for name, values, crc in zip(manifest["phases"], phases, expected):
        if values[0] != 12 or values[1] != crc or values[2] != 1:
            raise RuntimeError(f"{name} Host CRC32 failed: got=0x{values[1]:08x} expected=0x{crc:08x}")
    if header[13] != 0:
        raise RuntimeError(f"steady-state heap allocation count is {header[13]}")
    peripheral = struct.unpack_from("<4I", raw, PHASE_OFFSET + 3 * PHASE.size)
    if peripheral != (0, 0, 0, 0):
        raise RuntimeError(f"interrupt/timer state was not off at Breakpoint 1: {peripheral!r}")
    active = SNAPSHOT.unpack(snapshot_path.read_bytes())
    final = SNAPSHOT.unpack(teardown_path.read_bytes())
    if (active[0] & 0x1805) != 0x1805 or active[3] & 0x47 != 0x47 or active[4] & 1 != 1 or active[5] != 1:
        raise RuntimeError(f"Breakpoint 1 MMU/cache/SCU snapshot invalid: {active!r}")
    if (final[9] & 0x1805) or (final[10] & 0x47) or (final[11] & 1) or final[12]:
        raise RuntimeError(f"Breakpoint 2 teardown failed: {final!r}")
    flush_calls, pixels, copies, waveforms = [
        struct.unpack_from("<3I", raw, PHASE_OFFSET + 3 * PHASE.size + 16 + index * 12)
        for index in range(4)
    ]
    if (flush_calls[2], pixels[2], copies[2], waveforms[2]) != (1, 130 * 84, 0, 0):
        raise RuntimeError(f"idle clock workload mismatch: {flush_calls}, {pixels}, {copies}, {waveforms}")
    if header[3] in (2, 3, 4) and (flush_calls[0], copies[0], waveforms[0]) != (0, 0, 12):
        raise RuntimeError(f"live fast-path workload mismatch: {flush_calls}, {copies}, {waveforms}")
    if dump_framebuffer is not None:
        encoded = encoded_dump.read_bytes()
        if len(encoded) < RLE_HEADER.size:
            raise RuntimeError("physical DDR RLE framebuffer header is truncated")
        magic, raw_bytes, encoded_bytes, raw_crc = RLE_HEADER.unpack_from(encoded)
        if magic != 0x3443524C or raw_bytes != FRAMEBUFFER_BYTES or len(encoded) != 16 + encoded_bytes:
            raise RuntimeError("physical DDR RLE framebuffer header or length is invalid")
        raw = bytearray()
        if encoded_bytes % 4:
            raise RuntimeError("physical DDR RLE payload has a partial run")
        for offset in range(16, len(encoded), 4):
            run, pixel = struct.unpack_from("<2H", encoded, offset)
            if run == 0 or len(raw) + 2 * run > raw_bytes:
                raise RuntimeError("physical DDR RLE payload contains an invalid run length")
            raw.extend(struct.pack("<H", pixel) * run)
        if len(raw) != FRAMEBUFFER_BYTES:
            raise RuntimeError(f"decoded physical framebuffer has {len(raw)} bytes")
        dump_crc = zlib.crc32(raw) & 0xFFFFFFFF
        if dump_crc != raw_crc or dump_crc != header[20] or dump_crc != expected[2]:
            raise RuntimeError(f"physical DDR framebuffer CRC mismatch: RLE=0x{raw_crc:08x} data=0x{dump_crc:08x} result=0x{header[20]:08x} expected=0x{expected[2]:08x}")
        host_raw = archive / "host-reference.bin"
        if host_raw.read_bytes() != raw:
            raise RuntimeError("Host and physical DDR RGB565 framebuffers differ")
        dump_framebuffer.parent.mkdir(parents=True, exist_ok=True)
        dump_framebuffer.write_bytes(raw)
        build_root = archive.parent
        hardware_png = build_root / "c4_2_hw_framebuffer.png"
        host_png = build_root / "c4_2_host_ref.png"
        write_rgb565_png(dump_framebuffer, hardware_png, 2160, 1080)
        write_rgb565_png(host_raw, host_png, 2160, 1080)
        transfer = next(line for line in log_text.splitlines() if line.startswith("C4_RLE: "))
        (output / "framebuffer-verification.txt").write_text(
            f"{transfer}\nAHB-AP DDR RLE encoded={encoded_bytes} decoded={FRAMEBUFFER_BYTES} crc32=0x{dump_crc:08x} expected=0x{expected[2]:08x} byte_match=PASS\n",
            encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--repeats", type=int, choices=(2,), default=2)
    parser.add_argument("--timeout-seconds", type=int, default=240)
    parser.add_argument("--bridge-timeout-seconds", type=int, default=2400)
    parser.add_argument("--dump-framebuffer", type=Path)
    parser.add_argument("--native-dump", action="store_true",
                        help="Use native MPSSE AHB-AP streaming for the RLE payload")
    parser.add_argument("--ps-initialized", action="store_true",
                        help="Reuse the PS DDR initialization of the current board session")
    args = parser.parse_args()
    output = args.output if args.output else args.archive
    for repeat in range(args.repeats):
        run_once(args.archive, output / f"run-{repeat + 1}", args.timeout_seconds,
                 args.bridge_timeout_seconds, args.dump_framebuffer if repeat == 0 else None,
                 args.native_dump, args.ps_initialized or repeat > 0)
        print(f"completed volatile C4 run {repeat + 1}/{args.repeats}")
    parser_script = Path(__file__).with_name("parse_c4_results.py")
    completed = subprocess.run([sys.executable, "-B", str(parser_script),
        "--run-1", str(output / "run-1" / "results.bin"),
        "--run-2", str(output / "run-2" / "results.bin"),
        "--manifest", str(args.archive / "build-manifest.json"),
        "--output", str(output / "hardware-results.md")], check=False)
    if completed.returncode:
        raise SystemExit(completed.returncode)


if __name__ == "__main__":
    main()
