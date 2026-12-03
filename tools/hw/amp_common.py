"""Shared AMP hardware lifecycle and report helpers."""
from __future__ import annotations

import argparse
import ipaddress
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ZYNQ = ROOT / "zynq"
BUILD = ZYNQ / "build" / "amp" / "arm"
SCRIPTS = ZYNQ / "scripts"
LOADER = SCRIPTS / "run_amp_hardware.py"
SUITE = SCRIPTS / "test_amp_system.py"
sys.path.insert(0, str(SCRIPTS))
from test_amp_system import tcp_scpi


def positive_int(value: str) -> int:
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def ipv4(value: str) -> str:
    try:
        return str(ipaddress.IPv4Address(value))
    except ValueError as exc:
        raise argparse.ArgumentTypeError("expected the board's IPv4 address") from exc


def command(args: list[str], log: Path, timeout: int) -> None:
    with log.open("w", encoding="utf-8") as stream:
        stream.write(subprocess.list2cmdline(args) + "\n")
        stream.flush()
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        result = subprocess.run(args, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT,
                                timeout=timeout, check=False, env=env)
    if result.returncode:
        raise RuntimeError(f"Command exited {result.returncode}. See {log}")


def write_json(path: Path, value: object) -> None:
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    temporary.replace(path)


def new_archive(prefix: str = "") -> Path:
    archive = ZYNQ / "build" / "regress" / (prefix + datetime.now().strftime("%Y%m%d-%H%M%S"))
    archive.mkdir(parents=True)
    print(f"Archive: {archive}", flush=True)
    return archive


def hardware_helper():
    # Keep imports of the host JTAG dependency from emitting files in its checkout.
    previous = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        import run_amp_hardware

        return run_amp_hardware
    finally:
        sys.dont_write_bytecode = previous


def archive_manifest(archive: Path) -> dict:
    # This helper validates all five hashes without opening JTAG.
    if not ((BUILD / "amp-build-manifest.json").is_file()
            or (BUILD.parent / "amp-build-manifest.json").is_file()):
        raise FileNotFoundError("AMP build manifest missing. Run zynq/scripts/build_amp.ps1 first.")
    manifest = hardware_helper().verify_manifest(BUILD)
    if manifest["target"] != "zynq-7020-dual-core-amp":
        raise RuntimeError(f"Unexpected AMP manifest target: {manifest['target']!r}")
    path = BUILD / "amp-build-manifest.json"
    if not path.is_file():
        path = BUILD.parent / path.name
    shutil.copyfile(path, archive / path.name)
    hashes = {
        "amp_cpu0_ui.elf": manifest["cpu0"]["elf_sha256"],
        "amp_cpu0_ui.bin": manifest["cpu0"]["bin_sha256"],
        "amp_cpu1_net.elf": manifest["cpu1"]["elf_sha256"],
        "amp_cpu1_net.bin": manifest["cpu1"]["bin_sha256"],
        "ps_init.elf": manifest["ps_init_elf_sha256"],
    }
    write_json(archive / "sha256.json", hashes)
    return hashes


def boot_mode() -> int:
    return hardware_helper().boot_mode()


def jtag_read(address: int, length: int) -> bytes:
    link = hardware_helper().native_link()
    try:
        data = link.read_block(address, length)
        if len(data) != length:
            raise RuntimeError(f"Short JTAG read at {address:#010x}")
        return data
    finally:
        link.close()


def cpu1_teardown_fields(data: bytes) -> dict:
    # FreescopeNetStatus layout from zynq/net/net_status.h.
    words = struct.unpack("<55I", data)
    if words[:2] != (0x46534E31, 1):
        raise RuntimeError("CPU1 OCM status magic/version mismatch")
    return {"state": words[2], "error_code": words[3], "TXGO": (words[42] >> 3) & 1}


class AmpSession:
    def __init__(self, host: str, output: Path):
        self.host = host
        self.output = output
        self.needs_teardown = False

    def helper(self, action: str, timeout: int) -> None:
        command([sys.executable, str(LOADER), "--action", action, "--build", str(BUILD),
                 "--output", str(self.output)], self.output / f"{action}.log", timeout)

    def start(self) -> None:
        mode = boot_mode()
        write_json(self.output / "boot-mode.json", {"BOOT_MODE": f"{mode:#010x}", "jtag": (mode & 15) == 0})
        if mode & 15:
            raise RuntimeError(f"Requires JTAG boot mode, BOOT_MODE={mode:#010x}")
        self.needs_teardown = True
        self.helper("start", 360)

    def teardown(self) -> dict:
        log = self.output / "scpi-teardown.log"
        acknowledged = False
        with log.open("w", encoding="utf-8") as stream:
            for attempt in range(3):
                try:
                    reply = tcp_scpi(self.host, "SYST:TEARDOWN", timeout=2).strip()
                    stream.write(f"SYST:TEARDOWN -> {reply!r}\n")
                    acknowledged = reply == "OK TEARDOWN"
                    if acknowledged:
                        break
                except OSError as exc:
                    stream.write(f"SYST:TEARDOWN -> {exc}\n")
                if attempt < 2:
                    time.sleep(0.5)

        # The helper halts the cores. Call it only after the firmware reports parking.
        deadline = time.monotonic() + 10
        while True:
            magic, _, _, _, request, cpu1, cpu0 = struct.unpack("<7I", jtag_read(0x0F000000, 28))
            if (magic, request, cpu1, cpu0) == (0x4653414D, 1, 1, 1):
                break
            if time.monotonic() >= deadline:
                raise RuntimeError("Dual-core park handshake missing after SYST:TEARDOWN")
            time.sleep(0.2)

        self.helper("teardown-check", 100)
        status = json.loads((self.output / "status.json").read_text(encoding="utf-8"))
        regs = (self.output / "teardown-openocd.log").read_text(encoding="utf-8")
        match = re.search(r"AMP_SHARED: .*\bL2=(0x[0-9a-fA-F]+)\b", regs)
        cpu1_status = cpu1_teardown_fields(jtag_read(0x00020080, 220))
        checks = {
            "acknowledged": acknowledged,
            "cpu0_parked": status["cpu0_parked"],
            "cpu1_parked": status["cpu1_parked"],
            "L2": int(match[1], 16) if match else None,
            "TXGO": cpu1_status["TXGO"],
            "cpu1_state": cpu1_status["state"],
            "cpu1_error_code": cpu1_status["error_code"],
        }
        write_json(self.output / "teardown.json", checks)
        if (checks["cpu0_parked"], checks["cpu1_parked"], checks["L2"], checks["TXGO"],
                checks["cpu1_state"], checks["cpu1_error_code"]) != (1, 1, 0, 0, 3, 0):
            raise RuntimeError(f"Clean teardown verification failed: {checks}")
        self.needs_teardown = False
        return checks


def table(headers: list[str], rows: list[list[object]]) -> str:
    def line(cells: list[object]) -> str:
        return "| " + " | ".join(
            "n/a" if cell is None else str(cell).replace("|", r"\|").replace("\n", " ")
            for cell in cells
        ) + " |"

    return "\n".join([line(headers), line(["---"] * len(headers)), *(line(row) for row in rows)])


def report(archive: Path, title: str, result: str, metrics: str, notes: str) -> None:
    template = Path(__file__).with_name("report_template.md").read_text(encoding="utf-8")
    (archive / "report.md").write_text(
        template.format(title=title, result=result, metrics=metrics, notes=notes), encoding="utf-8"
    )
