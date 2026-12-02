#!/usr/bin/env python3
"""Live end-to-end dual-core AMP hardware verification using Python stdlib only."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import socket
import struct
import subprocess
import threading
import time
import urllib.request
import zlib


_DIRECT_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def http_get(base: str, path: str, timeout: float = 5.0) -> tuple[bytes, dict[str, str]]:
    req = urllib.request.Request(base + path, headers={"Accept-Encoding": "gzip"})
    with _DIRECT_OPENER.open(req, timeout=timeout) as resp:
        return resp.read(), {k.lower(): v for k, v in resp.headers.items()}


def tcp_scpi(host: str, command: str, port: int = 5025, timeout: float = 5.0) -> str:
    with socket.create_connection((host, port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall((command + "\n").encode("ascii"))
        data = b""
        while b"\n" not in data:
            chunk = sock.recv(4096)
            if not chunk:
                break
            data += chunk
        return data.decode("utf-8", errors="replace")


def ping_board(host: str, count: int) -> dict:
    proc = subprocess.run(
        ["ping", "-n", str(count), "-w", "1000", host],
        capture_output=True, text=True, check=False,
    )
    if proc.returncode != 0 or "100%" in proc.stdout:
        raise AssertionError(f"ping failed:\n{proc.stdout}\n{proc.stderr}")
    return {"count": count, "ok": True}


class StdlibWsClient:
    """Minimal RFC 6455 client built strictly on Python stdlib sockets."""

    def __init__(self, host: str, port: int = 80, path: str = "/ws", timeout: float = 5.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        ).encode("ascii")
        self.sock.sendall(req)
        self.buf = b""
        while b"\r\n\r\n" not in self.buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise AssertionError("WebSocket handshake closed prematurely")
            self.buf += chunk
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        head_str = head.decode("ascii", errors="replace")
        expected = base64.b64encode(
            hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()
        ).decode("ascii")
        if "101" not in head_str.splitlines()[0] or expected not in head_str:
            raise AssertionError(f"WebSocket handshake failed: {head_str}")

    def _read_exact(self, n: int) -> bytes:
        while len(self.buf) < n:
            chunk = self.sock.recv(max(4096, n - len(self.buf)))
            if not chunk:
                raise EOFError("WebSocket closed")
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def send_frame(self, opcode: int, payload: bytes) -> None:
        mask = os.urandom(4)
        length = len(payload)
        header = bytearray([0x80 | (opcode & 0x0F)])
        if length < 126:
            header.append(0x80 | length)
        elif length < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", length))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", length))
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        self.sock.sendall(bytes(header) + mask + masked)

    def send_text(self, text: str) -> None:
        self.send_frame(0x1, text.encode("utf-8"))

    def recv_frame(self) -> tuple[int, bytes]:
        b0, b1 = self._read_exact(2)
        opcode = b0 & 0x0F
        masked = (b1 & 0x80) != 0
        length = b1 & 0x7F
        if length == 126:
            length = struct.unpack("!H", self._read_exact(2))[0]
        elif length == 127:
            length = struct.unpack("!Q", self._read_exact(8))[0]
        mask = self._read_exact(4) if masked else None
        payload = self._read_exact(length)
        if mask is not None:
            payload = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
        return opcode, payload

    def close(self) -> None:
        try:
            self.send_frame(0x8, b"\x03\xe8")
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


def verify_wave_v2(frame: bytes) -> dict:
    if len(frame) < 96:
        raise AssertionError(f"Short waveform packet: {len(frame)} B")
    magic, version, hdr_bytes = struct.unpack_from("<IHH", frame, 0)
    if (magic, version, hdr_bytes) != (0x46535746, 2, 96):
        raise AssertionError(f"Bad WaveHeader v2: {(hex(magic), version, hdr_bytes)}")
    seq, ts_us = struct.unpack_from("<II", frame, 8)
    ch_mask, fmt, flags = struct.unpack_from("<BBH", frame, 16)
    pts, payload_bytes, expected_crc = struct.unpack_from("<III", frame, 20)
    if hdr_bytes + payload_bytes != len(frame):
        raise AssertionError(f"Payload length mismatch: {hdr_bytes}+{payload_bytes} != {len(frame)}")
    if flags & 4:
        actual_crc = zlib.crc32(frame[hdr_bytes:]) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            raise AssertionError(f"CRC32 mismatch on seq={seq}: {actual_crc:#x} != {expected_crc:#x}")
    return {"seq": seq, "ts_us": ts_us, "mask": ch_mask, "points": pts, "bytes": len(frame)}


def check_http(base: str) -> dict:
    raw, hdrs = http_get(base, "/")
    if hdrs.get("content-encoding") != "gzip" or len(raw) >= 24 * 1024:
        raise AssertionError(f"Root UI is not gzip < 24 KiB: encoding={hdrs.get('content-encoding')} size={len(raw)}")
    html = zlib.decompress(raw, 16 + zlib.MAX_WBITS).decode("utf-8")
    if "Freescope MXO5" not in html or "Diagram Set" not in html:
        raise AssertionError("Embedded HTML missing MXO5 markers")
    health, _ = http_get(base, "/health")
    if b"ok" not in health.lower():
        raise AssertionError(f"/health unexpected: {health!r}")
    status = json.loads(http_get(base, "/api/status")[0].decode("utf-8"))
    if status.get("link_mbps") != 1000:
        raise AssertionError(f"Link not 1000 Mbps: {status}")
    if status.get("hw_errors", 1) != 0:
        raise AssertionError(f"GEM0 hardware errors != 0: {status}")
    if status.get("steady_heap_allocs", 1) != 0:
        raise AssertionError(f"CPU0 steady heap allocs != 0: {status}")
    if status.get("cpu0_ui_fps", 0) < 60:
        raise AssertionError(f"CPU0 UI FPS below 60: {status}")
    status["root_gzip_bytes"] = len(raw)
    return status


def check_ws_and_remote_control(host: str, frames_required: int) -> dict:
    ws = StdlibWsClient(host, 80, "/ws", timeout=5.0)
    try:
        ws.send_text("STATE?")
        ws.send_text("WS:FPS 60")
        ws.send_text("WS:STREAM ON")
        initial = None
        frame_count = 0
        seq_gaps = 0
        last_seq = None
        t0 = time.monotonic()
        deadline = t0 + 15.0
        while frame_count < frames_required and time.monotonic() < deadline:
            op, data = ws.recv_frame()
            if op == 0x1:
                try:
                    obj = json.loads(data.decode("utf-8"))
                    if initial is None and "ch" in obj:
                        initial = obj
                except json.JSONDecodeError:
                    pass
            elif op == 0x2:
                meta = verify_wave_v2(data)
                if last_seq is not None and meta["seq"] != last_seq + 1:
                    seq_gaps += meta["seq"] - last_seq - 1
                last_seq = meta["seq"]
                frame_count += 1
        elapsed = max(0.001, time.monotonic() - t0)
        if frame_count < frames_required:
            raise AssertionError(f"Received only {frame_count}/{frames_required} WS frames")

        # Negative input-validation checks (must return ERR and must not mutate state).
        for bad_cmd in ("CH1:STATE MAYBE", "CH1:SCALE 500 garbage", "TIM:SCALE 500 extra"):
            bad_reply = tcp_scpi(host, bad_cmd).strip()
            if not bad_reply.startswith("ERR"):
                raise AssertionError(f"Malformed command {bad_cmd!r} was not rejected: {bad_reply!r}")

        commands = [
            "CH1:SCALE 500",
            "CH4:STATE OFF",
            "TIM:SCALE 500",
            "TRIG:SOUR 2",
            "UI:MEAS ON",
            "UI:CURSOR ON",
            "UI:MENU OPEN",
        ]
        for command in commands:
            ws.send_text(command)
            time.sleep(0.05)

        ws.send_text("STATE?")
        updated = None
        deadline = time.monotonic() + 4.0
        while time.monotonic() < deadline:
            op, data = ws.recv_frame()
            if op == 0x1:
                try:
                    obj = json.loads(data.decode("utf-8"))
                except json.JSONDecodeError:
                    continue
                if (
                    "ch" in obj
                    and obj["ch"][0].get("mv") == 500
                    and obj["ch"][3].get("on") is False
                    and obj.get("tb_ns") == 500
                    and obj.get("trig_src") == 2
                    and obj.get("cursor") == 1
                    and obj.get("menu") == 1
                    and obj.get("meas_on") == 1
                ):
                    updated = obj
                    break
        if updated is None:
            raise AssertionError("CPU0 did not reflect all remote commands in STATE?")
        if initial and updated.get("model_revision", 0) <= initial.get("model_revision", 0):
            raise AssertionError(f"model_revision did not advance: {initial} -> {updated}")
        if updated.get("pane_count") != 3:
            raise AssertionError(f"Expected 3 panes after CH4 OFF, got: {updated}")
        return {
            "frames": frame_count,
            "ws_fps": round(frame_count / elapsed, 2),
            "seq_gaps": seq_gaps,
            "initial": initial,
            "updated": updated,
        }
    finally:
        ws.close()


def check_concurrent_stress(host: str, tcp_bytes: int = 33554432) -> dict:
    """Simultaneously pull 32 MiB on TCP :5026 while streaming 60 FPS WS on :80 and polling CPU0 UI FPS."""
    base = f"http://{host}"
    before = check_http(base)

    ws_result = {"frames": 0, "crc_ok": 0, "error": None}
    stop_evt = threading.Event()

    def ws_worker() -> None:
        ws = None
        try:
            ws = StdlibWsClient(host, 80, "/ws", timeout=5.0)
            ws.send_text("WS:FPS 60")
            ws.send_text("WS:STREAM ON")
            while not stop_evt.is_set():
                op, data = ws.recv_frame()
                if op == 0x2:
                    verify_wave_v2(data)
                    ws_result["frames"] += 1
                    ws_result["crc_ok"] += 1
        except Exception as exc:
            if not stop_evt.is_set():
                ws_result["error"] = str(exc)
        finally:
            if ws is not None:
                ws.close()

    t_ws = threading.Thread(target=ws_worker, daemon=True)
    t_ws.start()
    time.sleep(0.25)

    during_samples = []
    poll_stop = threading.Event()

    def status_poller() -> None:
        while not poll_stop.is_set() and len(during_samples) < 4:
            try:
                during_samples.append(json.loads(http_get(base, "/api/status", timeout=2.0)[0].decode("utf-8")))
            except Exception:
                pass
            time.sleep(0.12)

    # Open TCP :5026 data sink, then trigger BENCH:SOURCE on :5025 to pull full 32 MiB.
    received = 0
    with socket.create_connection((host, 5026), timeout=5.0) as data_sock:
        data_sock.settimeout(10.0)
        t_poll = threading.Thread(target=status_poller, daemon=True)
        t0 = time.monotonic()
        reply = tcp_scpi(host, f"BENCH:SOURCE {tcp_bytes}")
        if "OK" not in reply:
            stop_evt.set()
            raise AssertionError(f"BENCH:SOURCE failed: {reply!r}")
        t_poll.start()
        while received < tcp_bytes:
            chunk = data_sock.recv(65536)
            if not chunk:
                break
            received += len(chunk)
        elapsed = max(0.001, time.monotonic() - t0)
        poll_stop.set()
        t_poll.join(timeout=2.0)

    time.sleep(0.25)
    stop_evt.set()
    t_ws.join(timeout=3.0)
    after = check_http(base)

    if ws_result["error"] is not None:
        raise AssertionError(f"Concurrent WS worker failed: {ws_result['error']}")
    if received != tcp_bytes:
        raise AssertionError(f"TCP bench truncated: {received}/{tcp_bytes} B")
    mbps = (received * 8.0) / (elapsed * 1e6)
    min_cpu0_fps = min([s.get("cpu0_ui_fps", 0) for s in during_samples] + [after.get("cpu0_ui_fps", 0)])
    if min_cpu0_fps < 60:
        raise AssertionError(f"CPU0 UI FPS dropped below 60 under concurrent 1G+WS load: {min_cpu0_fps}")

    return {
        "tcp_bytes": received,
        "tcp_seconds": round(elapsed, 4),
        "tcp_mbps": round(mbps, 2),
        "concurrent_ws_frames": ws_result["frames"],
        "cpu0_fps_before": before.get("cpu0_ui_fps"),
        "cpu0_mean_us_before": before.get("cpu0_mean_us"),
        "cpu0_fps_during": [s.get("cpu0_ui_fps") for s in during_samples],
        "cpu0_fps_after": after.get("cpu0_ui_fps"),
        "cpu0_mean_us_after": after.get("cpu0_mean_us"),
        "hw_errors_after": after.get("hw_errors"),
        "steady_heap_allocs_after": after.get("steady_heap_allocs"),
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="192.168.2.1")
    parser.add_argument("--frames", type=int, default=160)
    parser.add_argument("--no-teardown", action="store_true")
    parser.add_argument("--output-json", default="")
    args = parser.parse_args()

    ping_res = ping_board(args.host, 50)
    http_res = check_http(f"http://{args.host}")
    ws_res = check_ws_and_remote_control(args.host, args.frames)
    stress_res = check_concurrent_stress(args.host)
    syst_stat = tcp_scpi(args.host, "SYST:STAT?").strip()

    teardown_reply = None
    if not args.no_teardown:
        teardown_reply = tcp_scpi(args.host, "SYST:TEARDOWN").strip()
        if "OK" not in teardown_reply:
            raise AssertionError(f"SYST:TEARDOWN not acknowledged: {teardown_reply!r}")

    report = {
        "host": args.host,
        "ping": ping_res,
        "http_status": http_res,
        "ws_and_control": ws_res,
        "concurrent_stress": stress_res,
        "syst_stat": syst_stat,
        "teardown": teardown_reply,
    }
    text = json.dumps(report, indent=2)
    if args.output_json:
        with open(args.output_json, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
