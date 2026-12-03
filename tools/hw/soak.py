#!/usr/bin/env python3
"""Sample a volatile-RAM AMP run and optionally exercise recovery drills."""
from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import socket
import statistics
import struct
import threading
import time
from pathlib import Path

from amp_common import (
    AmpSession, archive_manifest, ipv4, jtag_read, new_archive, positive_int, report,
    table, tcp_scpi, write_json,
)
from test_amp_system import StdlibWsClient, http_get, verify_wave_v2

PRESETS = {"1h": 3600, "8h": 28800, "24h": 86400}
POOL_ERRORS = ("mem_err", "pbuf_err", "seg_err", "pool_err")
NETWORK_COUNTERS = ("hw_errors", "rx_drops", "tx_drops", "ws_frames_dropped")
WARMUP_FRAMES = 180
DEFAULT_WARMUP_SEC = 5


def nonnegative_int(value: str) -> int:
    number = int(value)
    if number < 0:
        raise argparse.ArgumentTypeError("must be a non-negative integer")
    return number


def status(host: str) -> dict:
    http = json.loads(http_get(f"http://{host}", "/api/status", timeout=2)[0])
    response = tcp_scpi(host, "SYST:STAT?", timeout=2)
    if not response.endswith("\n"):
        raise ValueError(f"Incomplete SYST:STAT? reply: {response!r}")
    fields = dict(field.split("=", 1) for field in response.split() if "=" in field)
    keys = ("mem_max", *POOL_ERRORS, "rx_drops", "tx_drops")
    values = {key: int(fields[key]) for key in keys}
    for key in ("cpu0_ui_fps", "steady_heap_allocs", "hw_errors", "ws_frames_dropped", "ws_clients"):
        values[key] = int(http[key])
    if values["cpu0_ui_fps"] <= 0 or any(value < 0 for value in values.values()):
        raise ValueError(f"Invalid AMP counters: {values}")
    return values


def wait_for_board(host: str, timeout_sec: float = 20.0) -> dict:
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        try:
            reading = status(host)
            if reading["cpu0_ui_fps"] > 0:
                return reading
        except (OSError, EOFError, ValueError):
            pass

        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        time.sleep(min(0.5, remaining))
    raise TimeoutError(f"Board at {host} did not become ready within {timeout_sec} seconds")


def depth_status(host: str) -> dict:
    response = tcp_scpi(host, "ACQ:MDEPTH?", timeout=2)
    points, sample_rate, busy = map(int, response.split())
    if points <= 0 or sample_rate <= 0 or busy not in (0, 1):
        raise ValueError(f"Invalid ACQ:MDEPTH? reply: {response!r}")
    return {"points": points, "sample_rate_hz": sample_rate, "busy": busy}


def stream(host: str) -> StdlibWsClient:
    ws = StdlibWsClient(host, timeout=2)
    try:
        ws.send_text("WS:FPS 60")
        ws.send_text("WS:STREAM ON")
    except BaseException:
        ws.close()
        raise
    return ws


def wave(ws: StdlibWsClient, deadline: float) -> dict:
    while time.monotonic() < deadline:
        opcode, payload = ws.recv_frame()
        if opcode == 2:
            return verify_wave_v2(payload)
        if opcode == 8:
            raise EOFError("Server closed the WebSocket")
        if opcode == 9:
            ws.send_frame(10, payload)
    raise TimeoutError("No waveform within the receive window")


class WaveMonitor:
    """Keep one WS client streaming across snapshots and count gaps per connection."""

    def __init__(self, host: str):
        self.host = host
        self.stop = threading.Event()
        self.failed = threading.Event()
        self.lock = threading.Lock()
        self.stats = {"frames": 0, "seq_gap": 0, "reconnects": 0, "last_error": None,
                      "unrecoverable_disconnect": None}
        self.worker = threading.Thread(target=self.receive, daemon=True)

    def __enter__(self) -> WaveMonitor:
        self.worker.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self.stop.set()
        self.worker.join()

    def receive(self) -> None:
        failures = 0
        while not self.stop.is_set():
            ws = None
            previous = None
            try:
                ws = stream(self.host)
                while not self.stop.is_set():
                    sequence = wave(ws, time.monotonic() + 2)["seq"]
                    with self.lock:
                        if previous is None and self.stats["frames"]:
                            self.stats["reconnects"] += 1
                        if previous is not None:
                            step = (sequence - previous) & 0xFFFFFFFF
                            if not 0 < step < 0x80000000:
                                raise ValueError(f"Invalid waveform sequence {previous} -> {sequence}")
                            self.stats["seq_gap"] += step - 1
                        self.stats["frames"] += 1
                    failures = 0
                    previous = sequence
            except Exception as exc:
                if self.stop.is_set():
                    return
                failures += 1
                with self.lock:
                    self.stats["last_error"] = f"{type(exc).__name__}: {exc}"
                    if failures >= 3:
                        self.stats["unrecoverable_disconnect"] = self.stats["last_error"]
                if failures >= 3:
                    self.failed.set()
                    return
                self.stop.wait(0.5)
            finally:
                if ws is not None:
                    ws.close()

    def snapshot(self) -> dict:
        with self.lock:
            return self.stats.copy()


def abort(sock: socket.socket) -> None:
    # Winsock uses two unsigned shorts for linger. POSIX uses two ints.
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                    struct.pack("HH" if os.name == "nt" else "ii", 1, 0))
    sock.close()


def refresh_drill(host: str) -> dict:
    def tab() -> int:
        ws = stream(host)
        try:
            for _ in range(30):
                wave(ws, time.monotonic() + 2)
            return 30
        finally:
            ws.close()

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        tabs = [pool.submit(tab) for _ in range(2)]
        for _ in range(8):
            root, headers = http_get(f"http://{host}", "/", timeout=2)
            if not root or headers.get("content-encoding") != "gzip":
                raise ValueError("Invalid UI response during refresh drill")
            status(host)
            time.sleep(0.05)
        frames = [tab.result() for tab in tabs]
    return {"refreshes": 8, "frames_per_tab": frames}


def slow_drill(host: str) -> dict:
    before = status(host)
    ws = stream(host)
    try:
        ws.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        # A small receive window and sparse reads force TCP backpressure.
        for _ in range(6):
            ws.sock.recv(256)
            time.sleep(1)
        during = status(host)
    finally:
        abort(ws.sock)
    after = status(host)
    drops = during["ws_frames_dropped"] - before["ws_frames_dropped"]
    if drops <= 0:
        raise RuntimeError("Slow client did not exercise the server's WS drop path")
    for key in (*POOL_ERRORS, "hw_errors", "steady_heap_allocs"):
        if during[key] != before[key] or after[key] != before[key]:
            raise RuntimeError(f"Slow client changed {key}: {before[key]} -> {during[key]} -> {after[key]}")
    return {"ws_drop_delta": drops, "before": before, "during": during, "after": after}


def reconnect_drill(host: str) -> dict:
    with socket.create_connection((host, 5025), timeout=2) as control:
        control.sendall(b"SYST:STAT?\n")
        abort(control)
    ws = stream(host)
    try:
        wave(ws, time.monotonic() + 2)
    finally:
        abort(ws.sock)
    recovered = retry_sample(lambda: status(host))
    ws = retry_sample(lambda: stream(host))
    try:
        frame = wave(ws, time.monotonic() + 2)
    finally:
        ws.close()
    return {"reconnected": True, "sequence": frame["seq"], "status": recovered}


def set_scpi(host: str, command: str) -> None:
    reply = tcp_scpi(host, command, timeout=2).strip()
    if reply != "OK":
        raise RuntimeError(f"{command} returned {reply!r}")


def wait_depth(host: str, points: int) -> dict:
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        current = depth_status(host)
        if current["points"] == points and current["busy"] == 0:
            return current
        time.sleep(0.1)
    raise TimeoutError(f"Capture never settled at {points} points")


def depth_drill(host: str) -> dict:
    transitions = []
    set_scpi(host, "ACQ:MODE RUN")
    previous = depth_status(host)["points"]
    for setting, points in (("64K", 65536), ("10M", 10000000)) * 3:
        set_scpi(host, f"ACQ:MDEPTH {setting}")
        current = wait_depth(host, points)
        if points != previous:
            transitions.append(current)
        previous = points
    set_scpi(host, "ACQ:MDEPTH AUTO")
    # Each newly committed capture used the alternate bank. Other commits are
    # possible between queries, so this is a lower bound during the drill.
    return {"confirmed_bank_switches": len(transitions), "transitions": transitions}


def retry_sample(read):
    last_error = None
    for attempt in range(3):
        try:
            return read()
        except (OSError, EOFError) as exc:
            last_error = exc
            if attempt < 2:
                time.sleep(0.5)
    raise ConnectionError(f"Unrecoverable disconnect after three attempts: {last_error}")


def fps_drift(fps: float, baseline: float) -> float:
    return (fps - baseline) * 100 / baseline


def anomalies(samples: list[dict]) -> list[str]:
    latest = samples[-1]
    findings = [f"{key}={latest[key]}" for key in ("hw_errors", "steady_heap_allocs", *POOL_ERRORS)
                if latest[key] > 0]
    if abs(latest["fps_drift_pct"]) > 5:
        findings.append(f"UI FPS drift {latest['fps_drift_pct']:+.2f}% exceeds 5%")
    if latest["ws_clients"] > 8:
        findings.append(f"WebSocket client count {latest['ws_clients']} exceeds limit 8")
    marks = [sample["mem_max"] for sample in samples[-4:]]
    if len(marks) == 4 and all(first < second for first, second in zip(marks, marks[1:])):
        findings.append(f"Suspected lwIP leak, four rising memory high-water samples: {marks}")
    if latest["ws"]["unrecoverable_disconnect"]:
        findings.append(f"Unrecoverable WS disconnect: {latest['ws']['unrecoverable_disconnect']}")
    return findings


def capture_incident(archive: Path, timeline: dict, findings: list[str]) -> None:
    incident = archive / "incident"
    incident.mkdir(exist_ok=True)
    write_json(incident / "trigger.json", {"findings": findings, "timeline": timeline})
    errors = {}
    for core, address, length in (("cpu0", 0x00020000, 128), ("cpu1", 0x00020080, 220)):
        try:
            (incident / f"{core}-ocm.bin").write_bytes(jtag_read(address, length))
        except Exception as exc:
            errors[core] = f"{type(exc).__name__}: {exc}"
    write_json(incident / "ocm-readback.json", {"errors": errors})


def warmup_monitor(monitor: WaveMonitor, warmup_sec: int) -> None:
    deadline = time.monotonic() + warmup_sec
    wait_sec = 0
    while not monitor.failed.wait(wait_sec):
        ws = monitor.snapshot()
        if warmup_sec == 0 or ws["frames"] >= WARMUP_FRAMES:
            return

        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(
                f"WS warmup received {ws['frames']} of {WARMUP_FRAMES} frames "
                f"within {warmup_sec} seconds"
            )
        wait_sec = min(remaining, 0.1)
    raise ConnectionError(
        f"Unrecoverable WS disconnect during warmup: {monitor.snapshot()['unrecoverable_disconnect']}"
    )


def collect(host: str, duration: int, interval: int, archive: Path, timeline: dict,
            warmup_sec: int = DEFAULT_WARMUP_SEC) -> list[str]:
    samples = timeline["snapshots"]
    notes = timeline.setdefault("notes", [])
    baseline_by_clients = {}
    client_count_note = (
        "Multiple WebSocket client counts were observed. UI FPS drift is compared with a separate "
        "baseline for each count."
    )
    with WaveMonitor(host) as monitor:
        warmup_monitor(monitor, warmup_sec)
        start = time.monotonic()
        deadline = start + duration
        target = start
        previous_time, previous_frames, previous_gaps = start, 0, 0
        while True:
            if monitor.failed.wait(max(0, target - time.monotonic())):
                findings = [f"Unrecoverable WS disconnect: {monitor.snapshot()['unrecoverable_disconnect']}"]
                capture_incident(archive, timeline, findings)
                return findings
            reading, depth = retry_sample(lambda: (status(host), depth_status(host)))
            ws = monitor.snapshot()
            taken = time.monotonic()
            window_sec = taken - previous_time
            ws_clients = reading["ws_clients"]
            baseline = baseline_by_clients.setdefault(ws_clients, reading["cpu0_ui_fps"])
            if len(baseline_by_clients) > 1 and client_count_note not in notes:
                notes.append(client_count_note)
            reading.update({
                "elapsed_sec": round(taken - start, 3), "depth": depth,
                "bank_switches_confirmed": timeline["drills"].get("depth", {}).get("confirmed_bank_switches", 0),
                "fps_drift_pct": fps_drift(reading["cpu0_ui_fps"], baseline),
                "baseline_ws_clients": ws_clients, "baseline_fps": baseline,
                "ws": ws,
                "ws_fps": round((ws["frames"] - previous_frames) / window_sec, 2)
                if samples and window_sec > 0 else None,
                "seq_gap": ws["seq_gap"] - previous_gaps if samples else 0,
            })
            ui_fps = [sample["cpu0_ui_fps"] for sample in samples] + [reading["cpu0_ui_fps"]]
            reading["ui_fps_summary"] = {"mean": statistics.mean(ui_fps), "min": min(ui_fps),
                                         "max": max(ui_fps), "baseline": baseline}
            samples.append(reading)
            write_json(archive / "timeline.json", timeline)
            findings = anomalies(samples)
            if findings:
                capture_incident(archive, timeline, findings)
                return findings
            if target == deadline:
                return []
            previous_time, previous_frames, previous_gaps = taken, ws["frames"], ws["seq_gap"]
            target = min(deadline, target + interval)


def render(archive: Path, timeline: dict) -> None:
    samples = timeline["snapshots"]
    fps = [sample["cpu0_ui_fps"] for sample in samples]
    ws_fps = [sample["ws_fps"] for sample in samples if sample["ws_fps"] is not None]
    latest = samples[-1] if samples else {}
    rows = [
        ["Requested duration (s)", timeline["duration_sec"]],
        ["Snapshots", len(samples)],
        ["CPU0 UI FPS mean / min / max",
         f"{statistics.mean(fps):.2f} / {min(fps)} / {max(fps)}" if fps else None],
        ["Maximum absolute UI FPS drift (%)",
         round(max(abs(sample["fps_drift_pct"]) for sample in samples), 2) if samples else None],
        ["Mean WS FPS", round(statistics.mean(ws_fps), 2) if ws_fps else None],
        ["WS sequence gaps", sum(sample["seq_gap"] for sample in samples) if samples else None],
        ["Verified bank switches during depth drill (lower bound)", latest.get("bank_switches_confirmed")],
        ["Final depth (points)", latest.get("depth", {}).get("points")],
        *[[key, latest.get(key)] for key in ("mem_max", *POOL_ERRORS, "steady_heap_allocs", *NETWORK_COUNTERS)],
        ["Dual-core teardown", "PASS" if timeline.get("teardown") else None],
    ]
    rows.extend([f"Drill {name}", data.get("result", "PASS")] for name, data in timeline["drills"].items())
    notes = [*timeline.get("notes", []), *timeline["errors"]]
    report(archive, "AMP hardware soak", timeline["result"], table(["Metric", "Value"], rows),
           "\n".join(f"- {note}" for note in notes))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=ipv4, default="192.168.2.1")
    parser.add_argument("--preset", choices=PRESETS, default="1h")
    parser.add_argument("--duration-sec", type=positive_int, help="override preset duration")
    parser.add_argument("--interval-sec", type=positive_int, default=600)
    parser.add_argument("--warmup-sec", type=nonnegative_int, default=DEFAULT_WARMUP_SEC,
                        help=f"maximum seconds to receive {WARMUP_FRAMES} WS frames "
                             "before sampling (default: %(default)s, 0 skips warmup)")
    parser.add_argument("--allow-unattended-over-1h", action="store_true")
    parser.add_argument("--drills", action="store_true", help="run bounded fault drills before the steady baseline")
    args = parser.parse_args(argv)
    duration = args.duration_sec if args.duration_sec is not None else PRESETS[args.preset]
    if duration > 3600 and not args.allow_unattended_over_1h:
        parser.error("soaks > 3600 s require --allow-unattended-over-1h and explicit user permission")

    archive = new_archive("soak-")
    timeline = {"host": args.host, "duration_sec": duration, "interval_sec": args.interval_sec,
                "warmup_sec": args.warmup_sec,
                "snapshots": [], "drills": {}, "errors": [], "notes": []}
    session = AmpSession(args.host, archive)
    try:
        timeline["sha256"] = archive_manifest(archive)
        session.start()
        wait_for_board(args.host)
        if args.drills:
            for name, drill in (("refresh", refresh_drill), ("slow", slow_drill),
                                ("reconnect", reconnect_drill), ("depth", depth_drill)):
                try:
                    timeline["drills"][name] = drill(args.host)
                except Exception as exc:
                    timeline["drills"][name] = {"result": "FAIL", "error": str(exc)}
                    raise
                write_json(archive / "timeline.json", timeline)
            time.sleep(2)
        timeline["errors"].extend(collect(args.host, duration, args.interval_sec, archive, timeline,
                                           args.warmup_sec))
    except (Exception, KeyboardInterrupt) as exc:
        timeline["errors"].append(f"{type(exc).__name__}: {exc}")
        if session.needs_teardown:
            try:
                capture_incident(archive, timeline, timeline["errors"])
            except (Exception, KeyboardInterrupt) as capture_error:
                timeline["errors"].append(f"Incident capture {type(capture_error).__name__}: {capture_error}")
    finally:
        if session.needs_teardown:
            try:
                timeline["teardown"] = session.teardown()
            except (Exception, KeyboardInterrupt) as exc:
                timeline["errors"].append(f"Teardown {type(exc).__name__}: {exc}")
    timeline["result"] = "FAIL" if timeline["errors"] else "PASS"
    write_json(archive / "timeline.json", timeline)
    render(archive, timeline)
    print(timeline["result"])
    return int(timeline["result"] != "PASS")


if __name__ == "__main__":
    raise SystemExit(main())
