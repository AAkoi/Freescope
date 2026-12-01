#!/usr/bin/env python3
"""Volatile JTAG loader and teardown check for the Zynq AMP images."""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

FREESDR_SCRIPTS = Path(r"G:\freesdr\freesdr-fw\scripts")
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore

OPENOCD = r"G:\dowmload\openocd\bin\openocd.exe"
OPENOCD_SCRIPTS = r"G:\dowmload\openocd\openocd\scripts"
BRIDGE = FREESDR_SCRIPTS / "freesdr_d2xx_openocd.py"
TARGET = OPENOCD_SCRIPTS + "/target/zynq_7000.cfg"
IPC = 0x0F000000
CPU0_BASE = 0x00100000
CPU1_BASE = 0x04000000


def native_link() -> Jtag:
    link = Jtag()
    link.dp_write(4, 0x50000020)
    link.power_up_debug()
    return link


def boot_mode() -> int:
    link = native_link()
    try:
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def openocd(commands: str, output: Path, timeout: int = 120) -> str:
    command = [sys.executable, str(BRIDGE), "--run", "--merge-output", "--timeout", str(timeout),
               "--openocd", OPENOCD, "--", "-s", OPENOCD_SCRIPTS, "-f", TARGET, "-c", commands]
    completed = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=timeout + 10, check=False)
    output.write_text(completed.stdout, encoding="utf-8")
    if completed.returncode != 0:
        raise RuntimeError(f"OpenOCD failed with exit code {completed.returncode}. See {output}")
    return completed.stdout


def verify_manifest(build: Path) -> dict:
    manifest_path = build / "amp-build-manifest.json"
    if not manifest_path.exists():
        manifest_path = build.parent / "amp-build-manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    entries = ((build / "amp_cpu0_ui.elf", manifest["cpu0"]["elf_sha256"]),
               (build / "amp_cpu0_ui.bin", manifest["cpu0"]["bin_sha256"]),
               (build / "amp_cpu1_net.elf", manifest["cpu1"]["elf_sha256"]),
               (build / "amp_cpu1_net.bin", manifest["cpu1"]["bin_sha256"]),
               (build / "ps_init.elf", manifest["ps_init_elf_sha256"]))
    for path, expected in entries:
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expected:
            raise RuntimeError(f"SHA-256 mismatch for {path}")
    return manifest


def action_start(build: Path, output: Path, timeout: int) -> None:
    mode = boot_mode()
    if mode & 0xF:
        raise RuntimeError(f"Requires JTAG boot mode, BOOT_MODE=0x{mode:08x}")
    # Clean volatile PS-only soft reset (returns both cores to JTAG BootROM wait loop).
    link = native_link()
    try:
        try:
            link.mem_write(0xF8000008, 0xDF0D)
            link.mem_write(0xF8000200, 1)
        except Exception:
            pass
    finally:
        link.close()
    time.sleep(0.3)
    manifest = verify_manifest(build)
    output.mkdir(parents=True, exist_ok=True)
    ps_init = (build / "ps_init.elf").resolve()
    ps_log = output / "ps-init-openocd.log"
    commands = f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.ahb
        set mode [lindex [read_memory 0xf800025c 32 1] 0]
        if {{($mode & 0xf) != 0}} {{ error "PS RAM download requires JTAG boot mode" }}
        targets zynq.cpu0
        halt
        targets zynq.cpu1
        halt
        reg cpsr 0x000001d3
        arm mcr 15 0 12 0 0 0
        set sctlr1 [arm mrc 15 0 1 0 0]
        arm mcr 15 0 1 0 0 [expr {{$sctlr1 & ~0x1805}}]
        arm mcr 15 0 8 7 0 0
        arm mcr 15 0 7 5 0 0
        arm mcr 15 0 7 5 6 0
        mww 0xf8f00100 0
        targets zynq.cpu0
        reg cpsr 0x000001d3
        arm mcr 15 0 12 0 0 0
        set sctlr [arm mrc 15 0 1 0 0]
        arm mcr 15 0 1 0 0 [expr {{$sctlr & ~0x1805}}]
        mww 0xe000b000 0
        mww 0xf8f01000 0
        mww 0xf8f00100 0
        mww 0xf8f02100 0
        targets zynq.ahb
        write_memory 0x00020000 32 {{0 0 0 0}}
        load_image {{{ps_init.as_posix()}}}
        targets zynq.cpu0
        resume 0
        wait_halt 15000
        shutdown
    """
    openocd(commands, ps_log, 90)
    images = ((build / "amp_cpu0_ui.bin", CPU0_BASE), (build / "amp_cpu1_net.bin", CPU1_BASE))
    link = native_link()
    try:
        for image, address in images:
            payload = image.read_bytes()
            payload += b"\0" * ((-len(payload)) & 3)
            start = time.monotonic()
            link.write_block(address, payload)
            if link.read_block(address, len(payload)) != payload:
                raise RuntimeError(f"JTAG readback mismatch for {image.name}")
            print(f"Loaded {image.name} ({len(payload)} bytes) to 0x{address:08x} in {time.monotonic()-start:.2f}s")
    finally:
        link.close()
    resume_log = output / "resume-openocd.log"
    openocd(f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.cpu0
        halt
        targets zynq.cpu1
        halt
        targets zynq.ahb
        write_memory 0x{IPC:08x} 32 {{0 0 0 0 0 0 0 0}}
        targets zynq.cpu1
        reg cpsr 0x000001d3
        reg pc 0x{CPU1_BASE:08x}
        targets zynq.cpu0
        reg cpsr 0x000001d3
        reg pc 0x{CPU0_BASE:08x}
        resume
        shutdown
    """, resume_log, 60)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        link = native_link()
        try:
            magic = link.mem_read(IPC)
            cpu0_ready = link.mem_read(IPC + 8)
            cpu1_ready = link.mem_read(IPC + 12)
        finally:
            link.close()
        if magic == 0x4653414D and cpu0_ready == 0xA4900001 and cpu1_ready == 0xA4910001:
            print(json.dumps({"ipc_magic": hex(magic), "cpu0_ready": hex(cpu0_ready),
                              "cpu1_ready": hex(cpu1_ready), "manifest": manifest["target"]}, indent=2))
            return
        time.sleep(0.25)
    raise TimeoutError("Both AMP cores did not report ready before timeout")


def action_status(output: Path) -> None:
    link = native_link()
    try:
        words = link.read_block(IPC, 64)
        ocm_words = link.read_block(0x00020000, 0x7c)
    finally:
        link.close()
    fields = struct.unpack_from("<16I", words)
    status = {"magic": f"0x{fields[0]:08x}", "version": fields[1], "cpu0_ready": f"0x{fields[2]:08x}",
              "cpu1_ready": f"0x{fields[3]:08x}", "teardown_req": fields[4],
              "cpu1_parked": fields[5], "cpu0_parked": fields[6],
              "ui_frames_rendered": fields[7], "ui_last_frame_us": fields[8],
              "ui_mean_frame_us": fields[9], "ui_p95_frame_us": fields[10],
              "ui_fps_milli": fields[11], "model_revision": fields[12],
              "waveform_revision": fields[13], "steady_heap_allocs": fields[14],
              "adc_mode": fields[15],
              "ocm_status": dict(zip(("magic", "version", "state", "error_code", "cpu0_ready",
                  "cpu1_ready", "teardown_req", "cpu1_parked", "cpu0_parked", "ui_frames_rendered",
                  "ui_last_frame_us", "ui_mean_frame_us", "ui_p95_frame_us", "ui_fps_milli",
                  "model_revision", "waveform_revision", "steady_heap_allocs", "adc_mode",
                  "rle_encoded_bytes", "framebuffer_crc32", "active_sctlr", "active_actlr",
                  "active_scu_ctrl", "active_l2_ctrl", "teardown_sctlr", "teardown_actlr",
                  "teardown_scu_ctrl", "teardown_l2_ctrl", "teardown_gicd_ctlr",
                  "teardown_gicc_ctlr", "teardown_timer_ctlr"), struct.unpack("<31I", ocm_words)))}
    output.mkdir(parents=True, exist_ok=True)
    (output / "status.json").write_text(json.dumps(status, indent=2), encoding="utf-8")
    print(json.dumps(status, indent=2))


def action_teardown(build: Path, output: Path, dump: bool) -> None:
    manifest = verify_manifest(build)
    # Wait non-intrusively via AHB-AP for both cores to finish teardown and park before halting via OpenOCD.
    park_deadline = time.monotonic() + 8.0
    while time.monotonic() < park_deadline:
        link = native_link()
        try:
            _, _, _, _, td, p1, p0 = struct.unpack("<7I", link.read_block(IPC, 28))
        finally:
            link.close()
        if td and p1 and p0:
            break
        time.sleep(0.2)
    action_status(output)
    teardown_log = output / "teardown-openocd.log"
    log_text = openocd(f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.cpu0
        halt
        set pc0 [lindex [reg pc] 2]
        set cpsr0 [lindex [reg cpsr] 2]
        set sctlr0 [arm mrc 15 0 1 0 0]
        set actlr0 [arm mrc 15 0 1 0 1]
        set gicc0 [lindex [read_memory 0xf8f00100 32 1] 0]
        echo "AMP_CPU0: PC=$pc0 CPSR=$cpsr0 SCTLR=$sctlr0 ACTLR=$actlr0 GICC=$gicc0"
        targets zynq.cpu1
        halt
        set pc1 [lindex [reg pc] 2]
        set cpsr1 [lindex [reg cpsr] 2]
        set sctlr1 [arm mrc 15 0 1 0 0]
        set actlr1 [arm mrc 15 0 1 0 1]
        set gicc1 [lindex [read_memory 0xf8f00100 32 1] 0]
        echo "AMP_CPU1: PC=$pc1 CPSR=$cpsr1 SCTLR=$sctlr1 ACTLR=$actlr1 GICC=$gicc1"
        targets zynq.cpu0
        set gicd [lindex [read_memory 0xf8f01000 32 1] 0]
        set scu [lindex [read_memory 0xf8f00000 32 1] 0]
        set l2 [lindex [read_memory 0xf8f02100 32 1] 0]
        set gem [lindex [read_memory 0xe000b000 32 1] 0]
        echo "AMP_SHARED: GICD=$gicd SCU=$scu L2=$l2 GEM=$gem"
        shutdown
    """, teardown_log, 60)
    parsed = {}
    for core in ("CPU0", "CPU1"):
        match = re.search(rf"AMP_{core}: PC=(0x[0-9a-fA-F]+) CPSR=(0x[0-9a-fA-F]+) SCTLR=(0x[0-9a-fA-F]+) ACTLR=(0x[0-9a-fA-F]+) GICC=(0x[0-9a-fA-F]+)", log_text)
        if not match:
            raise RuntimeError(f"Could not read {core} teardown registers. See {teardown_log}")
        parsed[core.lower()] = [int(value, 16) for value in match.groups()]
    shared_match = re.search(r"AMP_SHARED: GICD=(0x[0-9a-fA-F]+) SCU=(0x[0-9a-fA-F]+) L2=(0x[0-9a-fA-F]+) GEM=(0x[0-9a-fA-F]+)", log_text)
    if not shared_match:
        raise RuntimeError(f"Could not read shared teardown registers. See {teardown_log}")
    shared = [int(value, 16) for value in shared_match.groups()]
    link = native_link()
    try:
        ipc = link.read_block(IPC, 28)
        _, _, _, _, teardown, cpu1_parked, cpu0_parked = struct.unpack("<7I", ipc)
        if not teardown or not cpu1_parked or not cpu0_parked:
            raise RuntimeError("AMP teardown handshake is incomplete")
        for core in ("cpu0", "cpu1"):
            pc, cpsr, sctlr, actlr, gicc = parsed[core]
            park = int(manifest[core]["teardown_park"], 16)
            if not park <= pc <= park + 32:
                raise RuntimeError(f"{core} PC 0x{pc:08x} is outside teardown park {park:#x}")
            if (cpsr & 0x1f) != 0x13 or (sctlr & 0x1805) != 0 or gicc != 0:
                raise RuntimeError(f"{core} did not park in SVC with MMU/L1/GICC disabled")
        gicd, scu, l2, gem = shared
        if gicd != 0 or (scu & 1) != 0 or (l2 & 1) != 0 or (gem & 0x0c) != 0:
            raise RuntimeError("Shared GICD/SCU/PL310/GEM0 teardown state is invalid")
        if dump:
            header = link.read_block(0x11000000, 16)
            magic, raw_bytes, encoded_bytes, crc = struct.unpack("<4I", header)
            if magic != 0x3443524C or encoded_bytes == 0 or encoded_bytes > 0x007FFFF0:
                raise RuntimeError("Final framebuffer RLE header is invalid")
            packed = link.read_block(0x11000000, 16 + encoded_bytes)
            (output / "amp-framebuffer.rle").write_bytes(packed)
            raw = bytearray()
            for (runword,) in struct.iter_unpack("<I", packed[16:]):
                count, color = runword & 0xffff, runword >> 16
                raw.extend(struct.pack("<H", color) * count)
            if len(raw) != raw_bytes or zlib.crc32(raw) & 0xffffffff != crc:
                raise RuntimeError("Framebuffer RLE length or CRC32 validation failed")
            rgb = bytearray(raw_bytes // 2 * 3)
            for pixel, (value,) in enumerate(struct.iter_unpack("<H", raw)):
                red = ((value >> 11) & 0x1f) * 255 // 31
                green = ((value >> 5) & 0x3f) * 255 // 63
                blue = (value & 0x1f) * 255 // 31
                offset = pixel * 3
                rgb[offset:offset + 3] = bytes((red, green, blue))
            scanlines = bytearray()
            row_bytes = 2160 * 3
            for row in range(1080):
                scanlines.append(0)
                scanlines.extend(rgb[row * row_bytes:(row + 1) * row_bytes])

            def png_chunk(kind: bytes, payload: bytes) -> bytes:
                chunk = kind + payload
                checksum = zlib.crc32(chunk) & 0xffffffff
                return struct.pack(">I", len(payload)) + chunk + struct.pack(">I", checksum)

            png = (b"\x89PNG\r\n\x1a\n" +
                   png_chunk(b"IHDR", struct.pack(">IIBBBBB", 2160, 1080, 8, 2, 0, 0, 0)) +
                   png_chunk(b"IDAT", zlib.compress(scanlines, 6)) + png_chunk(b"IEND", b""))
            (output / "amp_hw_framebuffer.png").write_bytes(png)
            (output / "framebuffer-info.json").write_text(json.dumps(
                {"raw_bytes": raw_bytes, "encoded_bytes": encoded_bytes, "crc32": f"0x{crc:08x}"}, indent=2),
                encoding="utf-8")
    finally:
        link.close()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--action", choices=("start", "status", "teardown-check"), required=True)
    parser.add_argument("--build", type=Path, default=Path(__file__).resolve().parents[1] / "build" / "amp" / "arm")
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parents[1] / "build" / "amp" / "hardware")
    parser.add_argument("--timeout", type=int, default=60)
    parser.add_argument("--dump-framebuffer", action="store_true")
    args = parser.parse_args()
    if args.action == "start": action_start(args.build, args.output, args.timeout)
    elif args.action == "status": action_status(args.output)
    else: action_teardown(args.build, args.output, args.dump_framebuffer)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
