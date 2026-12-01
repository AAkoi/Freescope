#!/usr/bin/env python3
"""End-to-end M1/M2/M3 verification and performance baseline suite for Freescope N1."""

from __future__ import annotations

import argparse
import gzip
import json
import os
import re
import socket
import statistics
import struct
import subprocess
import time
import zlib
from urllib.parse import urlsplit
from pathlib import Path

WAVE_HDR = struct.Struct("<IHHIIBBHIII")
WAVE_MAGIC = 0x46535746
WAVE_V2_HDR = struct.Struct("<IHHIIBBHIII")


def connect_tcp(host: str, port: int, timeout: float) -> socket.socket:
    proxy = os.environ.get("ALL_PROXY") or os.environ.get("all_proxy") or os.environ.get("HTTPS_PROXY")
    if not proxy:
        return socket.create_connection((host, port), timeout=timeout)
    parsed = urlsplit(proxy if "://" in proxy else "http://" + proxy)
    proxy_host = parsed.hostname
    proxy_port = parsed.port or 80
    if proxy_host is None:
        raise RuntimeError(f"Invalid TCP proxy URL: {proxy}")
    sock = socket.create_connection((proxy_host, proxy_port), timeout=timeout)
    target = f"{host}:{port}"
    sock.sendall(f"CONNECT {target} HTTP/1.1\r\nHost: {target}\r\nProxy-Connection: Keep-Alive\r\n\r\n".encode("ascii"))
    response = bytearray()
    while b"\r\n\r\n" not in response:
        chunk = sock.recv(256)
        if not chunk:
            sock.close()
            raise ConnectionError("TCP proxy closed during CONNECT")
        response.extend(chunk)
        if len(response) > 2048:
            sock.close()
            raise ConnectionError("TCP proxy CONNECT response exceeded 2048 bytes")
    if not response.startswith(b"HTTP/1.1 200") and not response.startswith(b"HTTP/1.0 200"):
        sock.close()
        raise ConnectionError(f"TCP proxy rejected {target}: {bytes(response)!r}")
    sock.settimeout(timeout)
    return sock


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"Socket closed with {len(buf)}/{n} bytes")
        buf.extend(chunk)
    return bytes(buf)


class ControlClient:
    def __init__(self, host: str, port: int = 5025, timeout: float = 5.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.settimeout(timeout)
        self._buf = bytearray()

    def cmd(self, text: str) -> str:
        self.sock.sendall((text + "\n").encode("ascii"))
        while True:
            idx = self._buf.find(b"\n")
            if idx >= 0:
                line = self._buf[:idx].decode("ascii", errors="replace").strip()
                del self._buf[: idx + 1]
                return line
            chunk = self.sock.recv(1024)
            if not chunk:
                raise EOFError("Control socket closed")
            self._buf.extend(chunk)

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


def parse_kv(line: str) -> dict[str, str]:
    out = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def net_work_delta(stat_before: dict[str, str], stat_after: dict[str, str]) -> dict:
    """Active bare-metal network service duty cycle (GTC active poll iterations / total elapsed).
    Note: CPU0 runs a continuous bare-metal busy-poll loop without WFI sleep; this metric measures
    time spent in active network/protocol/DMA iterations, NOT hardware sleep-vs-busy CPU headroom."""
    work_us = max(0, int(stat_after["net_work_us"]) - int(stat_before["net_work_us"]))
    total_us = max(1, int(stat_after["loop_total_us"]) - int(stat_before["loop_total_us"]))
    pct = min(100.0, 100.0 * work_us / total_us)
    return {
        "delta_net_work_us": work_us,
        "delta_loop_total_us": total_us,
        "net_work_pct": round(pct, 2),
    }


def test_pure_cr_deadline(host: str) -> dict:
    s = socket.create_connection((host, 5025), timeout=3.0)
    s.settimeout(0.4)
    started = time.monotonic()
    try:
        for mark in (0.0, 4.0, 8.0):
            wait = mark - (time.monotonic() - started)
            if wait > 0:
                time.sleep(wait)
            s.sendall(b"\r")
            if mark < 8.0:
                try:
                    data = s.recv(1)
                    if not data:
                        raise RuntimeError("pure-CR client was evicted before its absolute deadline")
                except socket.timeout:
                    pass
        time.sleep(max(0.0, 10.5 - (time.monotonic() - started)))
        try:
            data = s.recv(1)
        except socket.timeout as exc:
            raise RuntimeError("pure-CR trickle bypassed the 10 second line deadline") from exc
        if data:
            raise RuntimeError(f"unexpected response to incomplete CR line: {data!r}")
    finally:
        s.close()
    return {"trickle_seconds": round(time.monotonic() - started, 2), "evicted": True}


def http_request(host: str, request: bytes) -> tuple[bytes, bytes]:
    s = socket.create_connection((host, 80), timeout=4.0)
    try:
        s.sendall(request)
        chunks = bytearray()
        while b"\r\n\r\n" not in chunks:
            part = s.recv(4096)
            if not part:
                break
            chunks.extend(part)
        boundary = chunks.find(b"\r\n\r\n")
        if boundary < 0:
            return bytes(chunks), b""
        head, body = bytes(chunks[:boundary]), bytearray(chunks[boundary + 4 :])
        length = 0
        for line in head.split(b"\r\n"):
            if line.lower().startswith(b"content-length:"):
                length = int(line.split(b":", 1)[1])
        while len(body) < length:
            part = s.recv(min(4096, length - len(body)))
            if not part:
                break
            body.extend(part)
        return head, bytes(body)
    finally:
        s.close()


def ws_masked(opcode: int, payload: bytes) -> bytes:
    mask = b"\x17\x52\xa9\x03"
    if len(payload) <= 125:
        head = bytes((0x80 | opcode, 0x80 | len(payload)))
    elif len(payload) <= 65535:
        head = bytes((0x80 | opcode, 0xFE, len(payload) >> 8, len(payload) & 255))
    else:
        raise ValueError("test payload too large")
    return head + mask + bytes(value ^ mask[i & 3] for i, value in enumerate(payload))


def ws_read_frame(sock: socket.socket) -> tuple[int, bytes]:
    first = recv_exact(sock, 2)
    length = first[1] & 0x7F
    if length == 126:
        length = struct.unpack(">H", recv_exact(sock, 2))[0]
    elif length == 127:
        length = struct.unpack(">Q", recv_exact(sock, 8))[0]
    return first[0] & 0x0F, recv_exact(sock, length)


def ws_connect(host: str) -> socket.socket:
    s = socket.create_connection((host, 80), timeout=4.0)
    key = "dGhlIHNhbXBsZSBub25jZQ=="
    s.sendall(("GET /ws HTTP/1.1\r\nHost: " + host +
               "\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\n"
               "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key + "\r\n\r\n").encode())
    response = bytearray()
    while b"\r\n\r\n" not in response:
        response.extend(s.recv(512))
    if b"101 Switching Protocols" not in response or b"Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=" not in response:
        raise RuntimeError(f"WebSocket handshake failed: {bytes(response)!r}")
    s.settimeout(2.0)
    return s


def test_http_ws(host: str) -> dict:
    index_head, compressed = http_request(host, b"GET / HTTP/1.1\r\nHost: scope\r\nConnection: close\r\n\r\n")
    raw = gzip.decompress(compressed)
    assert b"200 OK" in index_head and b"<title>Freescope Web Scope</title>" in raw and b"new WebSocket" in raw
    health_head, health = http_request(host, b"GET /health HTTP/1.1\r\nHost: scope\r\n\r\n")
    assert b"200 OK" in health_head and health == b"ok\n"
    api_head, api = http_request(host, b"GET /api/status HTTP/1.1\r\nHost: scope\r\n\r\n")
    assert b"200 OK" in api_head and json.loads(api)["web_http_requests"] >= 3
    missing, _ = http_request(host, b"GET /missing HTTP/1.1\r\nHost: scope\r\n\r\n")
    post, _ = http_request(host, b"POST / HTTP/1.1\r\nHost: scope\r\nContent-Length: 0\r\n\r\n")
    assert b"404 Not Found" in missing and b"405 Method Not Allowed" in post

    oversized = socket.create_connection((host, 80), timeout=3.0)
    oversized.settimeout(3.0)
    oversized.sendall(b"GET / HTTP/1.1\r\nX-Fill: " + b"A" * 2100)
    assert b"431" in oversized.recv(256)
    oversized.close()

    slow = socket.create_connection((host, 80), timeout=3.0)
    slow.settimeout(0.5)
    start = time.monotonic()
    try:
        slow.sendall(b"GET / HTTP/1.1\r\nHost: scope\r\nX-Trickle: a")
        for mark in (4.0, 8.0):
            time.sleep(max(0.0, mark - (time.monotonic() - start)))
            slow.sendall(b"a")
        time.sleep(max(0.0, 10.5 - (time.monotonic() - start)))
        try:
            if slow.recv(1):
                raise RuntimeError("HTTP header trickle unexpectedly returned data")
        except (ConnectionResetError, BrokenPipeError):
            pass
    finally:
        slow.close()

    ws = ws_connect(host)
    ws.sendall(ws_masked(1, b"*IDN?"))
    idn_seen = False
    while not idn_seen:
        opcode, ident = ws_read_frame(ws)
        idn_seen = opcode == 1 and b"Freescope," in ident
    ws.sendall(ws_masked(1, b"TIM:SCALE 500"))
    ws.sendall(ws_masked(1, b"TRIG:LEVEL 100"))
    ws.sendall(ws_masked(1, b"ACQ:AUTO"))
    ws.sendall(ws_masked(9, b"ping"))
    pong = False
    scale_payload = None
    while scale_payload is None:
        opcode, payload = ws_read_frame(ws)
        if opcode == 10 and payload == b"ping":
            pong = True
        elif opcode == 2 and len(payload) >= 96:
            fields = WAVE_HDR.unpack_from(payload)
            if fields[0] == WAVE_MAGIC and fields[1] == 2 and fields[2] == 96 and fields[5] & 1:
                scale_payload = payload[96 : 96 + fields[8]]
    ws.sendall(ws_masked(1, b"CH1:SCALE 500"))
    received = 1
    v2_frames = 1
    crc_checked = 1
    changed_after_scale = False
    deadline = time.monotonic() + 3.0
    while time.monotonic() < deadline:
        try:
            opcode, payload = ws_read_frame(ws)
        except socket.timeout:
            continue
        if opcode == 10 and payload == b"ping":
            pong = True
        elif opcode == 2:
            received += 1
            if len(payload) >= 96:
                fields = WAVE_HDR.unpack_from(payload)
                magic, version, header_bytes = fields[:3]
                seq, ts, mask, fmt, flags, pts, nbytes, crc = fields[3:]
                if magic == WAVE_MAGIC and version == 2 and header_bytes == 96 and len(payload) == 96 + nbytes:
                    v2_frames += 1
                    if flags & 4 and (zlib.crc32(payload[96:]) & 0xFFFFFFFF) == crc:
                        crc_checked += 1
                    else:
                        print(f"  [WS CRC MISMATCH] seq={seq} flags=0x{flags:x} got=0x{zlib.crc32(payload[96:]) & 0xFFFFFFFF:08x} hdr=0x{crc:08x} nbytes={nbytes}", flush=True)
                    if mask & 1 and payload[96 : 96 + pts] != scale_payload:
                        changed_after_scale = True
        if received >= 160 and pong:
            break
    ws.close()
    assert received >= 160 and v2_frames == received and crc_checked == received and pong and changed_after_scale, (
        f"ws check failed: received={received} v2={v2_frames} crc={crc_checked} pong={pong} scale_changed={changed_after_scale}"
    )

    bad_ws_key, _ = http_request(
        host,
        b"GET /ws HTTP/1.1\r\nHost: scope\r\nUpgrade: websocket\r\nConnection: notupgrade\r\n"
        b"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: invalidkey\r\n\r\n",
    )
    assert b"400 Bad Request" in bad_ws_key, f"expected 400 on invalid WS handshake, got {bad_ws_key!r}"

    bad = ws_connect(host)
    bad.sendall(b"\x81\x01x")
    opcode, payload = ws_read_frame(bad)
    bad.close()
    assert opcode == 8 and len(payload) >= 2 and struct.unpack(">H", payload[:2])[0] == 1002

    # Partial WS masked-frame trickle must be evicted by the 10 s absolute deadline
    ws_trickle = ws_connect(host)
    ws_trickle.sendall(ws_masked(1, b"WS:STREAM OFF"))
    time.sleep(0.15)
    ws_trickle.settimeout(0.4)
    try:
        while ws_trickle.recv(4096):
            pass
    except socket.timeout:
        pass
    t0 = time.monotonic()
    try:
        # Masked 10-byte text frame header (2 bytes) + trickle 1 mask byte at 4s and 8s (never completed)
        ws_trickle.sendall(b"\x81\x8a")
        for mark in (4.0, 8.0):
            time.sleep(max(0.0, mark - (time.monotonic() - t0)))
            ws_trickle.sendall(b"\x11")
        time.sleep(max(0.0, 10.6 - (time.monotonic() - t0)))
        evicted = False
        try:
            data = ws_trickle.recv(16)
            evicted = (data == b"")
        except (ConnectionResetError, BrokenPipeError):
            evicted = True
        assert evicted, "WS partial-frame trickle bypassed 10 s deadline"
    finally:
        ws_trickle.close()
    slow_reader = ws_connect(host)
    slow_reader.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    slow_reader.sendall(ws_masked(1, b"WS:DEPTH 1024"))
    fast_reader = ws_connect(host)
    fast_reader.sendall(ws_masked(1, b"WS:DEPTH 1024"))
    fast_reader.settimeout(0.5)
    fast_deadline = time.monotonic() + 2.0
    fast_frames = 0
    while time.monotonic() < fast_deadline:
        try:
            opcode, payload = ws_read_frame(fast_reader)
        except socket.timeout:
            continue
        if opcode == 2:
            fast_frames += 1
    slow_reader.close()
    fast_reader.close()
    assert fast_frames >= 90, f"slow WebSocket reader stalled a second client: {fast_frames} frames"
    return {"http_gzip_bytes": len(compressed), "ws_frames": received, "v2_crc_frames": crc_checked,
            "ping_pong": pong, "scale_waveform_changed": changed_after_scale,
            "unmasked_close_1002": True, "header_trickle_evicted": True,
            "slow_client_isolated": True, "fast_client_frames": fast_frames}


def run_ping(host: str, source_ip: str, count: int) -> dict:
    proc = subprocess.run(
        ["ping", "-S", source_ip, "-n", str(count), "-w", "1000", host],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=False,
    )
    out = proc.stdout
    sent_m = re.search(r"Sent\s*=\s*(\d+),\s*Received\s*=\s*(\d+),\s*Lost\s*=\s*(\d+)", out)
    if not sent_m:
        sent_m = re.search(r"已发送\s*=\s*(\d+)，已接收\s*=\s*(\d+)，丢失\s*=\s*(\d+)", out)
    rtt_m = re.search(r"Minimum\s*=\s*(\d+)ms,\s*Maximum\s*=\s*(\d+)ms,\s*Average\s*=\s*(\d+)ms", out)
    if not rtt_m:
        rtt_m = re.search(r"最短\s*=\s*(\d+)ms，最长\s*=\s*(\d+)ms，平均\s*=\s*(\d+)ms", out)
    res = {
        "returncode": proc.returncode,
        "sent": int(sent_m.group(1)) if sent_m else count,
        "received": int(sent_m.group(2)) if sent_m else 0,
        "lost": int(sent_m.group(3)) if sent_m else count,
        "min_ms": int(rtt_m.group(1)) if rtt_m else None,
        "max_ms": int(rtt_m.group(2)) if rtt_m else None,
        "avg_ms": int(rtt_m.group(3)) if rtt_m else None,
        "raw": out,
    }
    if res["received"] != count or res["lost"] != 0:
        raise RuntimeError(f"Ping failed: {res}")
    return res


def test_control_and_resilience(host: str) -> dict:
    c = ControlClient(host)
    try:
        idn = c.cmd("*IDN?")
        assert idn == "Freescope,Z7020-NetBase,0001,v0.2-web", f"Bad IDN: {idn}"
        stat = parse_kv(c.cmd("SYST:STAT?"))
        assert stat.get("mode") == "baremetal", f"Bad stat: {stat}"
        assert stat.get("phy_id") == "0x001cc870", f"Unexpected PHY ID: {stat}"
        assert stat.get("link_mbps") == "1000", f"Expected 1000 Mbps: {stat}"

        assert c.cmd("ACQ:MODE SINGLE") == "OK"
        assert c.cmd("ACQ:MODE?") == "SINGLE"
        assert c.cmd("ACQ:MODE RUN") == "OK"
        assert c.cmd("ACQ:DEPTH 4096") == "OK"
        assert c.cmd("ACQ:DEPTH?") == "4096"
        assert c.cmd("ACQ:DEPTH 999999").startswith("ERR")
        assert c.cmd("CH1:STATE ON") == "OK"
        assert c.cmd("CH2:STATE ON") == "OK"
        assert c.cmd("CH3:STATE ON") == "OK"
        assert c.cmd("CH4:STATE ON") == "OK"
        assert c.cmd("TRIG:LEVEL -125") == "OK"
        assert c.cmd("TRIG:LEVEL?") == "-125"
        assert c.cmd("TRIG:EDGE FALL") == "OK"
        assert c.cmd("TRIG:EDGE?") == "FALL"
        assert c.cmd("CH1:SCALE 500") == "OK"
        assert c.cmd("CH1:OFFSET -25") == "OK"
        assert c.cmd("TIM:SCALE 500") == "OK"
        assert c.cmd("TRIG:SOUR 2") == "OK"
        state = json.loads(c.cmd("STATE?"))
        assert state["tb_ns"] == 500 and state["trig_src"] == 2 and state["ch"][0]["mv"] == 500
        assert c.cmd("ACQ:AUTO") == "OK"
        assert c.cmd("BOGUS:CMD").startswith("ERR")

        # Resilience: partial, coalesced, and oversized lines
        c.sock.sendall(b"*ID")
        time.sleep(0.01)
        c.sock.sendall(b"N?\r\nACQ:MODE?\n")
        assert c.cmd("BENCH:ECHO sync") == "Freescope,Z7020-NetBase,0001,v0.2-web"
        # Drain the two queued responses
        r2 = c.cmd("BENCH:ECHO sync2")
        assert r2 == "RUN", f"Expected RUN got {r2}"
        # Drain sync and sync2 replies cleanly by reconnecting
    finally:
        c.close()

    # Oversized line + embedded NUL rejection + rapid reconnect stress (20 cycles)
    s_nul = socket.create_connection((host, 5025), timeout=3.0)
    try:
        s_nul.sendall(b"ACQ:RATE 1000\x00junk\n*IDN?\n")
        nul_data = b""
        while nul_data.count(b"\n") < 2:
            chunk = s_nul.recv(1024)
            if not chunk:
                break
            nul_data += chunk
        nul_lines = [ln.decode("ascii", errors="replace").strip() for ln in nul_data.splitlines()]
        assert nul_lines[0] == "ERR INVALID_LINE", f"Embedded NUL not rejected: {nul_lines}"
        assert nul_lines[1] == "Freescope,Z7020-NetBase,0001,v0.2-web", f"Post-NUL recovery failed: {nul_lines}"
    finally:
        s_nul.close()

    for _ in range(20):
        s = socket.create_connection((host, 5025), timeout=3.0)
        s.sendall(b"X" * 350 + b"\n*IDN?\n")
        data = b""
        while data.count(b"\n") < 2:
            chunk = s.recv(1024)
            if not chunk:
                break
            data += chunk
        lines = [ln.decode("ascii", errors="replace").strip() for ln in data.splitlines()]
        assert lines[0] == "ERR LINE_TOO_LONG", f"Oversized line handling failed: {lines}"
        assert lines[1] == "Freescope,Z7020-NetBase,0001,v0.2-web", f"Recovery failed: {lines}"
        s.close()

    # Incomplete-line / idle-slot saturation + 5th-client rejection + timeout recovery check:
    # Fill all 4 control slots (3 sending partial unterminated lines + 1 probe confirming ctrl_cli==4
    # before sending its own partial line), verify a 5th client is rejected while saturated, wait for
    # the 10 s idle timeout, verify all 4 stuck sockets are closed by the board, and confirm a fresh
    # client succeeds with ctrl_cli==1.
    stuck_socks = []
    fifth_rejected = False
    all_four_evicted = False
    saturated_ctrl_cli = 0
    recovered_ctrl_cli = 0
    try:
        for _ in range(3):
            s = socket.create_connection((host, 5025), timeout=3.0)
            s.sendall(b"PARTIAL_NO_NEWLINE")
            stuck_socks.append(s)
        # 4th slot: query SYST:STAT? to confirm ctrl_cli == 4, then leave it stuck with partial line.
        s4 = ControlClient(host, timeout=3.0)
        sat_stat = parse_kv(s4.cmd("SYST:STAT?"))
        saturated_ctrl_cli = int(sat_stat.get("ctrl_cli", "0"))
        assert saturated_ctrl_cli == 4, f"Expected 4 active ctrl slots, got {saturated_ctrl_cli}"
        s4.sock.sendall(b"PARTIAL_NO_NEWLINE")
        stuck_socks.append(s4.sock)

        # 5th client must be rejected (aborted/closed immediately by ctrl_accept_cb).
        try:
            s5 = socket.create_connection((host, 5025), timeout=2.0)
            s5.settimeout(2.0)
            try:
                s5.sendall(b"*IDN?\n")
                resp5 = s5.recv(128)
                fifth_rejected = (resp5 == b"")
            except OSError:
                fifth_rejected = True
            finally:
                s5.close()
        except OSError:
            fifth_rejected = True
        assert fifth_rejected, "5th control client was NOT rejected while all 4 slots were saturated"

        # Actively trickle 1 byte every 4 s (< 10 s silence timeout) to verify that the absolute
        # incomplete-line deadline STILL evicts all 4 stuck sockets despite sub-timeout traffic.
        time.sleep(4.0)
        for s in stuck_socks:
            s.sendall(b"x")
        time.sleep(4.0)
        for s in stuck_socks:
            s.sendall(b"y")
        time.sleep(3.8)

        # Verify all 4 stuck sockets were actually closed by the board.
        evicted_count = 0
        for s in stuck_socks:
            s.settimeout(1.0)
            try:
                rem = s.recv(64)
                if rem == b"":
                    evicted_count += 1
            except OSError:
                evicted_count += 1
        all_four_evicted = (evicted_count == 4)
        assert all_four_evicted, f"Expected all 4 trickle/idle slots evicted, got {evicted_count}/4"

        # Confirm server immediately accepts and answers a fresh control client with ctrl_cli == 1.
        c_rec = ControlClient(host, timeout=3.0)
        try:
            assert c_rec.cmd("*IDN?") == "Freescope,Z7020-NetBase,0001,v0.2-web"
            rec_stat = parse_kv(c_rec.cmd("SYST:STAT?"))
            recovered_ctrl_cli = int(rec_stat.get("ctrl_cli", "0"))
            assert recovered_ctrl_cli == 1, f"Expected ctrl_cli==1 after eviction, got {recovered_ctrl_cli}"
        finally:
            c_rec.close()
    finally:
        for s in stuck_socks:
            try:
                s.close()
            except OSError:
                pass

    # Measure 1-second no-traffic active-service duty cycle baseline (busy-poll loop).
    c_idle = ControlClient(host, timeout=3.0)
    try:
        st0 = parse_kv(c_idle.cmd("SYST:STAT?"))
        time.sleep(1.0)
        st1 = parse_kv(c_idle.cmd("SYST:STAT?"))
        idle_net_work = net_work_delta(st0, st1)
    finally:
        c_idle.close()

    return {
        "idn": idn,
        "initial_stat": stat,
        "embedded_nul_rejected": True,
        "resilience_reconnects": 20,
        "saturated_ctrl_cli": saturated_ctrl_cli,
        "fifth_client_rejected": fifth_rejected,
        "trickle_sub_timeout_sent": True,
        "all_four_idle_slots_evicted": all_four_evicted,
        "recovered_ctrl_cli": recovered_ctrl_cli,
        "idle_slot_eviction_verified": (
            saturated_ctrl_cli == 4 and fifth_rejected and all_four_evicted and recovered_ctrl_cli == 1
        ),
        "no_traffic_net_work": idle_net_work,
        "passed": True,
    }


def test_scpi_rtt(host: str, iterations: int = 500) -> dict:
    c = ControlClient(host)
    rtts_us = []
    try:
        for i in range(iterations):
            t0 = time.perf_counter_ns()
            resp = c.cmd(f"BENCH:ECHO seq_{i}")
            t1 = time.perf_counter_ns()
            if resp != f"ECHO seq_{i}":
                raise RuntimeError(f"Echo mismatch: {resp}")
            rtts_us.append((t1 - t0) / 1000.0)
    finally:
        c.close()
    rtts_us.sort()
    return {
        "iterations": iterations,
        "min_us": round(rtts_us[0], 2),
        "mean_us": round(statistics.mean(rtts_us), 2),
        "p50_us": round(rtts_us[int(0.50 * len(rtts_us))], 2),
        "p95_us": round(rtts_us[int(0.95 * len(rtts_us))], 2),
        "p99_us": round(rtts_us[int(0.99 * len(rtts_us))], 2),
        "max_us": round(rtts_us[-1], 2),
    }


def test_tcp_wave_stream(host: str, frame_count: int, fps: int, crc_on: bool) -> dict:
    c = ControlClient(host)
    data_sock = socket.create_connection((host, 5026), timeout=10.0)
    data_sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
    try:
        assert c.cmd("ACQ:DEPTH 4096") == "OK"
        assert c.cmd("STREAM:CRC " + ("ON" if crc_on else "OFF")) == "OK"
        st_before = parse_kv(c.cmd("SYST:STAT?"))
        assert c.cmd(f"STREAM:START TCP {fps}") == "OK"

        t0 = time.perf_counter()
        total_bytes = 0
        expected_seq = 0
        crc_checked = 0
        for _ in range(frame_count):
            hdr_raw = recv_exact(data_sock, WAVE_HDR.size)
            magic, ver, hdr_bytes, seq, ts_us, ch_mask, fmt, flags, pts, pay_len, pay_crc = (
                WAVE_HDR.unpack(hdr_raw)
            )
            if magic != WAVE_MAGIC or ver != 1 or hdr_bytes != 32:
                raise RuntimeError(f"Bad wave header: magic={magic:#x} ver={ver} hdr={hdr_bytes}")
            if seq != expected_seq:
                raise RuntimeError(f"Sequence gap: expected {expected_seq}, got {seq}")
            payload = recv_exact(data_sock, pay_len)
            if crc_on:
                calc = zlib.crc32(payload) & 0xFFFFFFFF
                if calc != pay_crc:
                    raise RuntimeError(f"CRC mismatch on seq={seq}: {calc:#x} != {pay_crc:#x}")
                crc_checked += 1
            total_bytes += WAVE_HDR.size + pay_len
            expected_seq += 1
        elapsed = time.perf_counter() - t0
        assert c.cmd("STREAM:STOP") == "OK"
        st_after = parse_kv(c.cmd("SYST:STAT?"))
    finally:
        data_sock.close()
        c.close()

    return {
        "frames": frame_count,
        "requested_fps": fps,
        "crc_on": crc_on,
        "crc_verified": crc_checked,
        "bytes": total_bytes,
        "elapsed_s": round(elapsed, 4),
        "measured_fps": round(frame_count / elapsed, 2),
        "mbps": round((total_bytes * 8.0) / elapsed / 1e6, 2),
        "mb_per_s": round(total_bytes / elapsed / 1e6, 2),
        "net_work": net_work_delta(st_before, st_after),
    }


def test_tcp_abrupt_disconnect_reconnect(host: str) -> dict:
    """Regression: abruptly disconnect data socket while zero-copy wave frames are in flight,
    immediately reconnect, and verify 50 continuous frames with 50/50 CRC32 PASS (zero stale data)."""
    c = ControlClient(host)
    try:
        assert c.cmd("ACQ:DEPTH 4096") == "OK"
        assert c.cmd("STREAM:CRC ON") == "OK"
        d1 = socket.create_connection((host, 5026), timeout=5.0)
        try:
            assert c.cmd("STREAM:START TCP 10000") == "OK"
            # Read 2 frames so pipeline has multiple unacked frames in flight, then drop cleanly/abruptly.
            for _ in range(2):
                hdr_raw = recv_exact(d1, WAVE_HDR.size)
                _, _, _, _, _, _, _, _, _, pay_len, _ = WAVE_HDR.unpack(hdr_raw)
                _ = recv_exact(d1, pay_len)
        finally:
            d1.close()

        # Immediately open a replacement data socket while old stream was active and restart cleanly.
        assert c.cmd("STREAM:STOP") == "OK"
        d2 = socket.create_connection((host, 5026), timeout=5.0)
        d2.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
        try:
            assert c.cmd("STREAM:START TCP 10000") == "OK"
            for expected_seq in range(50):
                hdr_raw = recv_exact(d2, WAVE_HDR.size)
                magic, ver, hdr_bytes, seq, _, _, _, _, _, pay_len, pay_crc = WAVE_HDR.unpack(hdr_raw)
                if magic != WAVE_MAGIC or ver != 1 or hdr_bytes != 32 or seq != expected_seq:
                    raise RuntimeError(f"Post-reconnect bad frame: magic={magic:#x} seq={seq} expected={expected_seq}")
                payload = recv_exact(d2, pay_len)
                if (zlib.crc32(payload) & 0xFFFFFFFF) != pay_crc:
                    raise RuntimeError(f"Post-reconnect CRC mismatch on seq={seq}")
            assert c.cmd("STREAM:STOP") == "OK"
        finally:
            d2.close()
    finally:
        c.close()
    return {"frames_verified": 50, "passed": True}


def test_udp_wave_stream(host: str, source_ip: str, duration_s: float, fps: int, crc_on: bool) -> dict:
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * 1024 * 1024)
    udp.bind((source_ip, 5027))
    udp.settimeout(0.05)

    c = ControlClient(host)
    seen_seqs: set[int] = set()
    received = 0
    total_bytes = 0
    crc_errors = 0
    malformed = 0
    duplicates = 0
    last_seq = None
    out_of_order = 0

    def process_pkt(pkt: bytes) -> None:
        nonlocal received, total_bytes, crc_errors, malformed, duplicates, last_seq, out_of_order
        if len(pkt) < WAVE_HDR.size:
            malformed += 1
            return
        magic, ver, hdr_bytes, seq, ts_us, ch_mask, fmt, flags, pts, pay_len, pay_crc = (
            WAVE_HDR.unpack_from(pkt, 0)
        )
        if magic != WAVE_MAGIC or ver != 1 or hdr_bytes != 32 or len(pkt) != 32 + pay_len:
            malformed += 1
            return
        if crc_on:
            if (flags & 0x0004) == 0 or (zlib.crc32(pkt[32:]) & 0xFFFFFFFF) != pay_crc:
                crc_errors += 1
        if seq in seen_seqs:
            duplicates += 1
        else:
            seen_seqs.add(seq)
        if last_seq is not None and seq <= last_seq:
            out_of_order += 1
        last_seq = seq
        received += 1
        total_bytes += len(pkt)

    try:
        assert c.cmd("STREAM:CRC " + ("ON" if crc_on else "OFF")) == "OK"
        st_before = parse_kv(c.cmd("SYST:STAT?"))
        assert c.cmd(f"STREAM:START UDP {fps} 5027") == "OK"
        t0 = time.perf_counter()
        deadline = t0 + duration_s
        while time.perf_counter() < deadline:
            try:
                pkt, _ = udp.recvfrom(2048)
            except socket.timeout:
                continue
            process_pkt(pkt)
        assert c.cmd("STREAM:STOP") == "OK"
        st_after = parse_kv(c.cmd("SYST:STAT?"))
        # Drain in-flight packets already emitted before STREAM:STOP took effect.
        drain_end = time.perf_counter() + 0.15
        while time.perf_counter() < drain_end:
            try:
                pkt, _ = udp.recvfrom(2048)
            except socket.timeout:
                continue
            process_pkt(pkt)
        elapsed = time.perf_counter() - t0 - 0.15
        if elapsed <= 0.0:
            elapsed = duration_s
        bstat = parse_kv(c.cmd("BENCH:STAT?"))
    finally:
        c.close()
        udp.close()

    board_sent = int(bstat.get("udp_frames", "0"))
    unique_received = len(seen_seqs)
    missing_vs_board = max(0, board_sent - unique_received)
    loss_pct = (100.0 * missing_vs_board / board_sent) if board_sent > 0 else 100.0

    if malformed > 0 or crc_errors > 0 or out_of_order > 0 or duplicates > 0:
        raise RuntimeError(
            f"UDP integrity error @ fps={fps}: malformed={malformed} crc_errors={crc_errors} "
            f"out_of_order={out_of_order} duplicates={duplicates}"
        )
    if board_sent == 0 or unique_received == 0:
        raise RuntimeError(f"UDP stream received no frames @ fps={fps}")
    if missing_vs_board != 0:
        raise RuntimeError(
            f"UDP packet loss @ fps={fps}: missing_vs_board={missing_vs_board} "
            f"(board_sent={board_sent}, unique_received={unique_received}, loss_pct={loss_pct:.4f}%)"
        )

    return {
        "requested_fps": fps,
        "crc_on": crc_on,
        "duration_s": round(elapsed, 4),
        "received_frames": received,
        "unique_received_frames": unique_received,
        "board_tx_frames": board_sent,
        "lost_frames_vs_board_tx": missing_vs_board,
        "loss_pct": round(loss_pct, 4),
        "duplicates": duplicates,
        "out_of_order": out_of_order,
        "malformed": malformed,
        "crc_errors": crc_errors,
        "mbps": round((total_bytes * 8.0) / elapsed / 1e6, 2),
        "mb_per_s": round(total_bytes / elapsed / 1e6, 2),
        "net_work": net_work_delta(st_before, st_after),
    }


def test_tcp_throughput(host: str, total_bytes: int = 32 * 1024 * 1024) -> dict:
    # 1) Board -> PC (BENCH:SOURCE)
    c = ControlClient(host)
    d = socket.create_connection((host, 5026), timeout=15.0)
    d.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
    try:
        st_src_before = parse_kv(c.cmd("SYST:STAT?"))
        assert c.cmd(f"BENCH:SOURCE {total_bytes}") == "OK"
        t0 = time.perf_counter()
        got = 0
        while got < total_bytes:
            chunk = d.recv(65536)
            if not chunk:
                raise EOFError(f"SOURCE closed early at {got}/{total_bytes}")
            got += len(chunk)
        t_src = time.perf_counter() - t0
        st_src_after = parse_kv(c.cmd("SYST:STAT?"))
        bstat_src = parse_kv(c.cmd("BENCH:STAT?"))
    finally:
        d.close()
        c.close()

    # 2) PC -> Board (BENCH:SINK)
    c = ControlClient(host)
    d = socket.create_connection((host, 5026), timeout=15.0)
    d.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1024 * 1024)
    payload = bytes((i & 0xFF) for i in range(65536))
    try:
        st_sink_before = parse_kv(c.cmd("SYST:STAT?"))
        assert c.cmd("BENCH:SINK ON") == "OK"
        t0 = time.perf_counter()
        sent = 0
        while sent < total_bytes:
            n = min(len(payload), total_bytes - sent)
            d.sendall(payload[:n])
            sent += n
        # Wait until board confirms all bytes received
        deadline = time.perf_counter() + 10.0
        bstat_sink = {}
        while time.perf_counter() < deadline:
            bstat_sink = parse_kv(c.cmd("BENCH:STAT?"))
            if int(bstat_sink.get("sink_bytes", "0")) >= total_bytes:
                break
            time.sleep(0.01)
        t_sink = time.perf_counter() - t0
        st_sink_after = parse_kv(c.cmd("SYST:STAT?"))
        sink_confirmed = int(bstat_sink.get("sink_bytes", "0"))
        assert c.cmd("BENCH:SINK OFF") == "OK"
        if sink_confirmed != total_bytes:
            raise RuntimeError(
                f"TCP BENCH:SINK incomplete: board confirmed {sink_confirmed}/{total_bytes} bytes"
            )
    finally:
        d.close()
        c.close()

    return {
        "bytes": total_bytes,
        "board_to_pc": {
            "elapsed_s": round(t_src, 4),
            "mbps": round((total_bytes * 8.0) / t_src / 1e6, 2),
            "mb_per_s": round(total_bytes / t_src / 1e6, 2),
            "net_work": net_work_delta(st_src_before, st_src_after),
            "board_stat": bstat_src,
        },
        "pc_to_board": {
            "elapsed_s": round(t_sink, 4),
            "mbps": round((total_bytes * 8.0) / t_sink / 1e6, 2),
            "mb_per_s": round(total_bytes / t_sink / 1e6, 2),
            "net_work": net_work_delta(st_sink_before, st_sink_after),
            "board_stat": bstat_sink,
        },
    }


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="192.168.2.1")
    parser.add_argument("--source-ip", default="192.168.2.10")
    parser.add_argument(
        "--arm-build",
        type=Path,
        default=Path(__file__).resolve().parents[1] / "build" / "arm-net",
    )
    parser.add_argument("--output", type=Path, default=Path("build/net/run-1/results.json"))
    parser.add_argument("--teardown", action="store_true")
    args = parser.parse_args()

    # Strictly validate sibling start-status.json and manifest hashes before running.
    start_status_path = args.output.parent / "start-status.json"
    manifest_path = args.arm_build / "net-build-manifest.json"
    if not start_status_path.exists():
        raise RuntimeError(f"Missing required start-status.json in run dir: {start_status_path}")
    if not manifest_path.exists():
        raise RuntimeError(f"Missing required net-build-manifest.json: {manifest_path}")
    start_st = json.loads(start_status_path.read_text(encoding="utf-8"))
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    image_hashes = {}
    for st_key, mf_key in (
        ("ps_init_elf_sha256", "ps_init_elf"),
        ("net_server_elf_sha256", "net_server_elf"),
        ("net_server_bin_sha256", "net_server_bin"),
    ):
        val = start_st.get(st_key)
        expected = manifest.get(mf_key)
        if not val or not expected or val != expected:
            raise RuntimeError(f"Hash binding mismatch for {st_key}: start-status={val} vs manifest={expected}")
        image_hashes[st_key] = val

    results = {}
    print("[1/6] Ping test (50 packets)...", flush=True)
    results["ping"] = run_ping(args.host, args.source_ip, 50)
    print(f"  Ping OK: {results['ping']['received']}/{results['ping']['sent']} avg={results['ping']['avg_ms']}ms")

    print("[N2/1] Pure-CR control deadline and embedded HTTP/WebSocket checks...", flush=True)
    results["pure_cr_deadline"] = test_pure_cr_deadline(args.host)
    results["http_ws"] = test_http_ws(args.host)
    print(f"  N2 HTTP gzip={results['http_ws']['http_gzip_bytes']} B, v2 frames={results['http_ws']['ws_frames']}, pure-CR eviction verified")

    print("[2/6] Control SCPI-lite, NUL rejection, 4-slot trickle eviction & baseline...", flush=True)
    results["control"] = test_control_and_resilience(args.host)
    print(
        f"  Control OK: {results['control']['idn']} PHY={results['control']['initial_stat'].get('phy_id')} "
        f"no_traffic_net_work={results['control']['no_traffic_net_work']['net_work_pct']}%"
    )

    print("[3/6] SCPI RTT latency (500 round-trips)...", flush=True)
    results["scpi_rtt"] = test_scpi_rtt(args.host, 500)
    print(f"  RTT OK: mean={results['scpi_rtt']['mean_us']}us p95={results['scpi_rtt']['p95_us']}us p99={results['scpi_rtt']['p99_us']}us")

    print("[4/6] TCP waveform stream (1000 frames x 4ch x 4096 pts, CRC ON/OFF + abrupt reconnect)...", flush=True)
    results["tcp_wave_crc_on"] = test_tcp_wave_stream(args.host, 1000, 10000, True)
    results["tcp_wave_crc_off"] = test_tcp_wave_stream(args.host, 1000, 10000, False)
    results["tcp_wave_reconnect"] = test_tcp_abrupt_disconnect_reconnect(args.host)
    print(
        f"  TCP wave CRC ON : {results['tcp_wave_crc_on']['measured_fps']} FPS "
        f"({results['tcp_wave_crc_on']['mbps']} Mbps, net_work={results['tcp_wave_crc_on']['net_work']['net_work_pct']}%)"
    )
    print(
        f"  TCP wave CRC OFF: {results['tcp_wave_crc_off']['measured_fps']} FPS "
        f"({results['tcp_wave_crc_off']['mbps']} Mbps, net_work={results['tcp_wave_crc_off']['net_work']['net_work_pct']}%)"
    )

    print("[5/6] UDP waveform stream (1440 B/pkt, CRC ON @ 2000/5000/10000 FPS, CRC OFF @ 20000 FPS)...", flush=True)
    results["udp_wave"] = [
        test_udp_wave_stream(args.host, args.source_ip, 2.0, 2000, True),
        test_udp_wave_stream(args.host, args.source_ip, 2.0, 5000, True),
        test_udp_wave_stream(args.host, args.source_ip, 2.0, 10000, True),
        test_udp_wave_stream(args.host, args.source_ip, 2.0, 20000, False),
    ]
    for item in results["udp_wave"]:
        print(
            f"  UDP fps={item['requested_fps']} crc={item['crc_on']}: {item['mbps']} Mbps "
            f"loss={item['loss_pct']}% crc_err={item['crc_errors']} net_work={item['net_work']['net_work_pct']}%"
        )

    print("[6/6] Pure TCP bidirectional throughput (32 MiB each way)...", flush=True)
    results["tcp_throughput"] = test_tcp_throughput(args.host, 32 * 1024 * 1024)
    print(
        f"  Board->PC: {results['tcp_throughput']['board_to_pc']['mbps']} Mbps "
        f"({results['tcp_throughput']['board_to_pc']['mb_per_s']} MB/s, net_work={results['tcp_throughput']['board_to_pc']['net_work']['net_work_pct']}%)"
    )
    print(
        f"  PC->Board: {results['tcp_throughput']['pc_to_board']['mbps']} Mbps "
        f"({results['tcp_throughput']['pc_to_board']['mb_per_s']} MB/s, net_work={results['tcp_throughput']['pc_to_board']['net_work']['net_work_pct']}%)"
    )

    c = ControlClient(args.host)
    try:
        results["final_stat"] = parse_kv(c.cmd("SYST:STAT?"))
        print(f"  Final HW stats: {results['final_stat']}")
        if args.teardown:
            resp = c.cmd("SYST:TEARDOWN")
            assert resp == "OK TEARDOWN", f"Teardown rejected: {resp}"
            results["teardown_sent"] = True
            print("  Sent SYST:TEARDOWN -> OK TEARDOWN")
    finally:
        c.close()

    results["image_hashes"] = image_hashes
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(results, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Saved full results to {args.output}")


if __name__ == "__main__":
    main()
