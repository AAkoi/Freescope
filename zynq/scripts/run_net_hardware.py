#!/usr/bin/env python3
"""Volatile PS-only loader and teardown verifier for Freescope net_server.elf.

Strictly enforces JTAG boot mode (BOOT_MODE low nibble == 0). Never writes
QSPI, SD, FTDI EEPROM, eFuse, or any PL bitstream.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import time
from pathlib import Path

FREESDR_ROOT = Path(r"G:\freesdr\freesdr-fw")
FREESDR_SCRIPTS = FREESDR_ROOT / "scripts"
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore

OPENOCD = r"G:\dowmload\openocd\bin\openocd.exe"
OPENOCD_SCRIPTS = r"G:\dowmload\openocd\openocd\scripts"
BRIDGE = FREESDR_SCRIPTS / "freesdr_d2xx_openocd.py"
TARGET_CFG = OPENOCD_SCRIPTS + "/target/zynq_7000.cfg"

STATUS_STRUCT = struct.Struct("<55I")
STATUS_FIELDS = (
    "magic", "version", "state", "error_code",
    "ip_addr_be", "netmask_be", "gw_addr_be", "mac_hi", "mac_lo",
    "phy_addr", "phy_id", "link_speed_mbps", "full_duplex",
    "timer_hz", "uptime_ms", "irq_count", "spurious_irq_count",
    "rx_frames", "tx_frames", "rx_drops", "tx_drops",
    "hw_fcs_errors", "hw_align_errors", "hw_rx_res_errors", "hw_rx_overruns", "hw_tx_underruns",
    "ctrl_connections", "stream_frames_sent", "stream_frames_dropped",
    "bench_sink_bytes", "bench_source_bytes",
    "active_sctlr", "active_ttbr0", "active_actlr", "active_scu_ctrl", "active_l2_ctrl",
    "teardown_sctlr", "teardown_actlr", "teardown_scu_ctrl", "teardown_l2_ctrl",
    "teardown_gem_nwctrl", "teardown_gem_imr", "teardown_gem_txsr",
    "teardown_gicd_ctlr", "teardown_gicc_ctlr",
    "lwip_mem_err", "lwip_mem_max", "lwip_pbuf_err", "lwip_seg_err",
    "lwip_other_pool_err", "net_work_ms",
    "web_http_requests", "ws_clients", "ws_frames_sent", "ws_frames_dropped",
)


def parse_status(raw: bytes) -> dict:
    vals = STATUS_STRUCT.unpack_from(raw)
    return dict(zip(STATUS_FIELDS, vals))


def read_boot_mode() -> int:
    link = Jtag()
    try:
        link.dp_write(4, 0x50000020)
        link.power_up_debug()
        return link.mem_read(0xF800025C)
    finally:
        link.close()


def read_ocm_status_native() -> dict:
    link = Jtag()
    try:
        link.dp_write(4, 0x50000020)
        link.power_up_debug()
        raw = link.read_block(0x00020000, STATUS_STRUCT.size)
        return parse_status(raw)
    finally:
        link.close()


def run_openocd(commands: str, log_path: Path, timeout_s: int = 180) -> str:
    cmd = [
        sys.executable,
        str(BRIDGE),
        "--run",
        "--merge-output",
        "--timeout",
        str(timeout_s),
        "--openocd",
        OPENOCD,
        "--",
        "-s",
        OPENOCD_SCRIPTS,
        "-f",
        TARGET_CFG,
        "-c",
        commands,
    ]
    with log_path.open("w", encoding="utf-8") as stream:
        completed = subprocess.run(cmd, stdout=stream, stderr=subprocess.STDOUT, check=False)
    text = log_path.read_text(encoding="utf-8", errors="replace")
    if completed.returncode != 0:
        raise RuntimeError(f"OpenOCD failed (rc={completed.returncode}). See {log_path}\n{text[-800:]}")
    return text


def action_start(arm_build: Path, output: Path, wait_seconds: int) -> None:
    output.mkdir(parents=True, exist_ok=True)
    # Remove any stale per-run artifacts before starting so a failed run never leaves old hashes.
    for stale in ("start-status.json", "status.json", "teardown-status.json", "teardown-status.bin", "results.json"):
        (output / stale).unlink(missing_ok=True)
    mode = read_boot_mode()
    if mode & 0xF:
        raise RuntimeError(
            f"Blocked: BOOT_MODE 0xF800025C = 0x{mode:08x}. Requires cold JTAG boot mode (low nibble 0)."
        )

    manifest = json.loads((arm_build / "net-build-manifest.json").read_text(encoding="utf-8-sig"))
    ps_init = (arm_build / "ps_init.elf").resolve()
    net_elf = (arm_build / "net_server.elf").resolve()
    net_bin = (arm_build / "net_server.bin").resolve()
    verified_hashes = {}
    for img, key in (
        (ps_init, "ps_init_elf"),
        (net_elf, "net_server_elf"),
        (net_bin, "net_server_bin"),
    ):
        actual = hashlib.sha256(img.read_bytes()).hexdigest()
        expected = manifest.get(key)
        if not expected or actual != expected:
            raise RuntimeError(f"SHA-256 mismatch for {img}: {actual} != {expected}")
        verified_hashes[f"{key}_sha256"] = actual

    abort_addrs = sorted({int(v, 16) for v in manifest.get("abort_handlers", {}).values()})
    abort_bps = "\n".join(f"bp {addr:#x} 4 hw" for addr in abort_addrs)

    # Phase 1: Run ps_init.elf via OpenOCD to initialize DDR3, PLLs, and MIO.
    ps_init_cmds = f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.ahb
        set mode [lindex [read_memory 0xf800025c 32 1] 0]
        if {{($mode & 0xf) != 0}} {{ error "PS RAM download requires JTAG boot mode" }}
        targets zynq.cpu0
        halt
        reg cpsr 0x000001d3
        arm mcr 15 0 12 0 0 0
        set old_sctlr [arm mrc 15 0 1 0 0]
        if {{($old_sctlr & 0x1805) != 0}} {{
            arm mcr 15 0 1 0 0 [expr {{$old_sctlr & ~0x1805}}]
        }}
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
        targets zynq.ahb
        set ps_init_res [read_memory 0x00020000 32 4]
        echo "FREESCOPE_PS_INIT: $ps_init_res"
        if {{[lindex $ps_init_res 0] != 0x5053494e ||
             [lindex $ps_init_res 1] != 0 || ([lindex $ps_init_res 2] & 0xf) != 0}} {{
            error "ps_init failed"
        }}
        shutdown
    """
    run_openocd(ps_init_cmds, output / "ps-init-openocd.log", timeout_s=90)

    # Phase 2: Fast native FT2232H MPSSE upload of net_server.bin to DDR 0x00100000 (~78 KiB/s) + verify!
    net_bin = (arm_build / "net_server.bin").resolve()
    payload = net_bin.read_bytes()
    padded = payload + (b"\x00" * ((-len(payload)) & 3))
    t0 = time.monotonic()
    link = Jtag()
    try:
        link.dp_write(4, 0x50000020)
        link.power_up_debug()
        link.write_block(0x00100000, padded)
        verify = link.read_block(0x00100000, len(padded))
        if verify != padded:
            raise RuntimeError("Native MPSSE DDR readback verification failed for net_server.bin")
    finally:
        link.close()
    dt = time.monotonic() - t0
    print(f"Native MPSSE loaded & verified {len(padded)} bytes at 0x00100000 in {dt:.2f}s", flush=True)

    # Phase 3: Set abort breakpoints and resume CPU0 at 0x00100000 via short OpenOCD session.
    resume_cmds = f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.cpu0
        halt
        {abort_bps}
        resume 0x00100000
        shutdown
    """
    run_openocd(resume_cmds, output / "start-openocd.log", timeout_s=60)

    deadline = time.monotonic() + wait_seconds
    status = None
    while time.monotonic() < deadline:
        time.sleep(0.25)
        status = read_ocm_status_native()
        if status["magic"] == 0x46534E31 and status["state"] in (2, 0xDEAD0001):
            break

    if status is None or status["magic"] != 0x46534E31:
        raise RuntimeError(f"net_server did not publish OCM status within {wait_seconds}s: {status}")

    status["mpsse_load_bytes"] = len(padded)
    status["mpsse_load_seconds"] = round(dt, 4)
    status.update(verified_hashes)
    (output / "start-status.json").write_text(json.dumps(status, indent=2), encoding="utf-8")
    print(json.dumps(status, indent=2))
    if status["state"] != 2:
        raise RuntimeError(f"net_server entered unexpected state={status['state']:#x} err={status['error_code']}")


def action_status(output: Path) -> None:
    status = read_ocm_status_native()
    output.mkdir(parents=True, exist_ok=True)
    (output / "status.json").write_text(json.dumps(status, indent=2), encoding="utf-8")
    print(json.dumps(status, indent=2))


def action_teardown_check(arm_build: Path, output: Path) -> None:
    output.mkdir(parents=True, exist_ok=True)
    dump_bin = output / "teardown-status.bin"
    dump_bin.unlink(missing_ok=True)
    commands = f"""
        target create zynq.ahb mem_ap -dap zynq.dap -ap-num 0
        init
        targets zynq.cpu0
        halt
        set pc [lindex [reg pc] 2]
        set cpsr [lindex [reg cpsr] 2]
        set sctlr [arm mrc 15 0 1 0 0]
        set actlr [arm mrc 15 0 1 0 1]
        set dfsr [arm mrc 15 0 5 0 0]
        set ifsr [arm mrc 15 0 5 0 1]
        echo "FREESCOPE_TEARDOWN_PC: $pc CPSR=$cpsr DFSR=$dfsr IFSR=$ifsr"
        echo "FREESCOPE_TEARDOWN_SCTLR: $sctlr"
        echo "FREESCOPE_TEARDOWN_ACTLR: $actlr"
        targets zynq.ahb
        dump_image {{{dump_bin.as_posix()}}} 0x00020000 4096
        shutdown
    """
    log_text = run_openocd(commands, output / "teardown-openocd.log", timeout_s=60)
    status = parse_status(dump_bin.read_bytes())

    m = re.search(r"FREESCOPE_TEARDOWN_PC:\s*(0x[0-9a-fA-F]+)\s+CPSR=(0x[0-9a-fA-F]+)", log_text)
    if not m:
        raise RuntimeError(f"Could not parse teardown PC/CPSR from {output / 'teardown-openocd.log'}")
    td_pc = int(m.group(1), 16)
    td_cpsr = int(m.group(2), 16)
    status["teardown_pc"] = f"0x{td_pc:08x}"
    status["teardown_cpsr"] = f"0x{td_cpsr:08x}"
    (output / "teardown-status.json").write_text(json.dumps(status, indent=2), encoding="utf-8")
    print(json.dumps(status, indent=2))

    if status["magic"] != 0x46534E31 or status["state"] != 3:
        raise RuntimeError(f"Teardown status invalid: magic={status['magic']:#x} state={status['state']}")
    if (td_cpsr & 0x1F) != 0x13:
        raise RuntimeError(f"CPU0 not parked in ARM SVC mode (0x13): CPSR=0x{td_cpsr:08x}")
    manifest_path = arm_build / "net-build-manifest.json"
    if not manifest_path.exists():
        raise RuntimeError(f"Missing manifest for teardown PC check: {manifest_path}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    park_addr = int(manifest["teardown_park_addr"], 16)
    if not (park_addr <= td_pc <= park_addr + 32):
        raise RuntimeError(
            f"CPU0 teardown PC 0x{td_pc:08x} outside freescope_net_teardown_park [0x{park_addr:08x}, +32]"
        )
    if (status["teardown_sctlr"] & 0x1805) != 0 or (status["teardown_actlr"] & 0x47) != 0:
        raise RuntimeError(f"MMU/cache not disabled on teardown: {status}")
    if (status["teardown_scu_ctrl"] & 1) != 0 or status["teardown_l2_ctrl"] != 0:
        raise RuntimeError(f"SCU/L2 not disabled on teardown: {status}")
    if (status["teardown_gem_nwctrl"] & 0xC) != 0 or (status["teardown_gem_imr"] & 0x0CD6) != 0x0CD6:
        raise RuntimeError(f"GEM0 TX/RX or IRQs not disabled on teardown: {status}")
    if (status["teardown_gem_txsr"] & 0x8) != 0:
        raise RuntimeError(f"GEM0 TX DMA still active (TXGO=1) on teardown: {status}")
    if status["teardown_gicd_ctlr"] != 0 or status["teardown_gicc_ctlr"] != 0:
        raise RuntimeError(f"GIC distributor/CPU interface not disabled on teardown: {status}")
    if "current mode: Abort" in log_text or "current mode: Undefined" in log_text:
        raise RuntimeError(f"CPU0 entered exception mode during teardown. See {output / 'teardown-openocd.log'}")
    print(
        f"TEARDOWN VERIFIED CLEAN (SVC CPSR=0x{td_cpsr:08x}, PC=0x{td_pc:08x} inside "
        f"freescope_net_teardown_park@0x{park_addr:08x}, GEM0 TXGO=0, MMU/L1/L2/SCU/GEM0/GIC all disabled)"
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--action", choices=("start", "status", "teardown-check"), required=True)
    parser.add_argument("--arm-build", type=Path, default=Path("build/arm-net"))
    parser.add_argument("--output", type=Path, default=Path("build/net/current"))
    parser.add_argument("--wait-seconds", type=int, default=15)
    args = parser.parse_args()

    if args.action == "start":
        action_start(args.arm_build, args.output, args.wait_seconds)
    elif args.action == "status":
        action_status(args.output)
    elif args.action == "teardown-check":
        action_teardown_check(args.arm_build, args.output)


if __name__ == "__main__":
    main()
