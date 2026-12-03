#!/usr/bin/env python3
"""Offline tests for the AMP hardware tools. All board I/O is mocked."""
from __future__ import annotations

import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, call, patch

import amp_common
import regress
import soak


HOST = "192.168.2.1"


def reading(fps=100, mem_max=1024, **values):
    return {"cpu0_ui_fps": fps, "mem_max": mem_max, "steady_heap_allocs": 0, "ws_clients": 1,
            **dict.fromkeys((*soak.POOL_ERRORS, *soak.NETWORK_COUNTERS), 0), **values}


def suite_result():
    counters = dict.fromkeys(("hw_fcs", "hw_align", "hw_rx_res", "hw_rx_ovr", "hw_tx_urun",
                              "rx_drops", "tx_drops", "mem_err", "pbuf_err", "seg_err", "pool_err",
                              "steady_heap_allocs", "ws_frames_dropped"), 0)
    counters["mem_max"] = 1024
    return {
        "ping": {"ok": True, "count": 50},
        "http_status": {"root_gzip_bytes": 1000, "cpu0_ui_fps": 100, "cpu0_mean_us": 10000,
                        "cpu0_p95_us": 10300, "link_mbps": 1000},
        "ws_and_control": {"frames": 160, "seq_gaps": 0, "ws_fps": 59.8},
        "concurrent_stress": {"tcp_mbps": 500, "tcp_bytes": 33554432, "concurrent_ws_frames": 55,
                              "cpu0_fps_after": 100, "cpu0_fps_during": [90, 100]},
        "syst_stat": " ".join(f"{key}={value}" for key, value in counters.items()),
    }


class MockBoard:
    def __init__(self):
        self.events = []
        self.mode = 0
        self.txgo = 0
        self.l2 = 0
        self.suite_error = False

    def command(self, args, log, timeout):
        if "--action" in args:
            action = args[args.index("--action") + 1]
            self.events.append(action)
            if action == "teardown-check":
                amp_common.write_json(log.parent / "status.json", {"cpu0_parked": 1, "cpu1_parked": 1})
                (log.parent / "teardown-openocd.log").write_text(
                    f"AMP_SHARED: GICD=0x0 SCU=0x2 L2={self.l2:#x} GEM=0x0\n", encoding="utf-8"
                )
        else:
            self.events.append("suite")
            if self.suite_error:
                raise RuntimeError("suite failed")
            if "--no-teardown" not in args or Path(args[1]) != amp_common.SUITE:
                raise AssertionError(f"Unexpected suite invocation: {args}")
            amp_common.write_json(Path(args[-1]), suite_result())

    def scpi(self, host, command, **kwargs):
        self.events.append(command)
        if command == "SYST:TEARDOWN":
            return "OK TEARDOWN\n"
        raise AssertionError(command)

    def read(self, address, length):
        self.events.append((address, length))
        if address == 0x0F000000:
            return struct.pack("<7I", 0x4653414D, 1, 0, 0, 1, 1, 1)
        if address == 0x00020080:
            words = [0] * 55
            words[:3] = [0x46534E31, 1, 3]
            words[42] = self.txgo << 3
            return struct.pack("<55I", *words)
        if address == 0x00020000:
            return bytes(length)
        raise AssertionError(hex(address))


class FaultTransport:
    """Network boundary for executing the actual four drills and steady sampler."""

    def __init__(self, fps_samples=()):
        self.commands = []
        self.paths = []
        self.clients = []
        self.resets = []
        self.points = 4096
        self.slow = False
        self.drops = 0
        self.fps_samples = iter(fps_samples)
        self.normal_samples = False

    def http_get(self, base, path, **kwargs):
        self.paths.append(path)
        if path == "/":
            return b"mock gzip", {"content-encoding": "gzip"}
        fps = next(self.fps_samples, 100) if self.normal_samples else 100
        if self.slow:
            self.drops = 7
        return json.dumps(reading(fps=fps, ws_frames_dropped=self.drops)).encode(), {}

    def scpi(self, host, command, **kwargs):
        self.commands.append(command)
        if command == "SYST:STAT?":
            return "mem_max=1024 rx_drops=0 tx_drops=0 mem_err=0 pbuf_err=0 seg_err=0 pool_err=0\n"
        if command == "ACQ:MDEPTH?":
            return f"{self.points} 250000000 0\n"
        if command.startswith("ACQ:MDEPTH "):
            self.points = {"64K": 65536, "10M": 10000000, "AUTO": 4096}[command.split()[1]]
            if self.points == 4096:
                self.normal_samples = True
        elif command != "ACQ:MODE RUN":
            raise AssertionError(command)
        return "OK\n"

    def ws(self, host, timeout):
        ws = Mock()
        ws.sock.recv.return_value = b"x"
        ws.sock.recv.side_effect = self.slow_read
        self.clients.append(ws)
        return ws

    def slow_read(self, size):
        self.slow = True
        return bytes(size)

    def abort(self, sock):
        self.resets.append(sock)
        self.slow = False
        sock.close()


class MockMonitor:
    def __init__(self, host):
        self.failed = Mock()
        self.failed.wait.return_value = False
        self.frames = 0

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        pass

    def snapshot(self):
        self.frames += 60
        return {"frames": self.frames, "seq_gap": 0, "reconnects": 0, "last_error": None,
                "unrecoverable_disconnect": None}


class HardwareToolsTest(unittest.TestCase):
    def setUp(self):
        self.cleanup = contextlib.ExitStack()
        self.addCleanup(self.cleanup.close)
        parent = amp_common.ZYNQ / "build" / "regress"
        parent.mkdir(parents=True, exist_ok=True)
        self.output = Path(self.cleanup.enter_context(tempfile.TemporaryDirectory(dir=parent)))
        self.board = MockBoard()
        for module in (regress, soak):
            self.cleanup.enter_context(patch.object(module, "new_archive", return_value=self.output))
            self.cleanup.enter_context(patch.object(module, "archive_manifest", return_value={}))
        self.cleanup.enter_context(patch.object(regress, "command", side_effect=self.board.command))
        self.cleanup.enter_context(patch.object(amp_common, "command", side_effect=self.board.command))
        self.cleanup.enter_context(patch.object(amp_common, "boot_mode", side_effect=lambda: self.board.mode))
        self.cleanup.enter_context(patch.object(amp_common, "tcp_scpi", side_effect=self.board.scpi))
        self.cleanup.enter_context(patch.object(amp_common, "jtag_read", side_effect=self.board.read))
        self.cleanup.enter_context(patch.object(soak, "jtag_read", side_effect=self.board.read))
        self.cleanup.enter_context(contextlib.redirect_stdout(io.StringIO()))

    def load(self, name):
        return json.loads((self.output / name).read_text(encoding="utf-8"))

    def test_wait_for_board_retries_transient_failures_and_zero_fps(self):
        attempts = [TimeoutError("NIC is still coming up"), reading(fps=0), reading()]
        with (patch.object(soak, "status", side_effect=attempts) as status,
              patch.object(soak.time, "monotonic", side_effect=[0, 0, 0, 0.5, 0.5, 1]),
              patch.object(soak.time, "sleep") as sleep):
            self.assertEqual(soak.wait_for_board(HOST, timeout_sec=2), reading())

        self.assertEqual(status.call_args_list, [call(HOST)] * 3)
        self.assertEqual(sleep.call_args_list, [call(0.5)] * 2)

    def test_three_regress_cycles(self):
        self.assertEqual(regress.main(["--repeats", "3"]), 0)
        summary = self.load("summary.json")
        self.assertTrue(summary["consistency"]["pass"])
        self.assertEqual(len(summary["runs"]), 3)
        self.assertEqual(self.board.events, [
            "start", "suite", "SYST:TEARDOWN", (0x0F000000, 28), "teardown-check", (0x00020080, 220)
        ] * 3)
        for index in range(1, 4):
            self.assertTrue(self.load(f"run-{index}/boot-mode.json")["jtag"])
            self.assertEqual(self.load(f"run-{index}/teardown.json")["TXGO"], 0)
        self.assertIn("| Metric | Run 1 | Run 2 | Run 3 |",
                      (self.output / "report.md").read_text(encoding="utf-8"))
        self.assertIn("| WS backpressure drops (stress) | 0 | 0 | 0 |",
                      (self.output / "report.md").read_text(encoding="utf-8"))

    def test_non_jtag_mode_never_starts_or_tears_down(self):
        self.board.mode = 0x10F
        self.assertEqual(regress.main(["--repeats", "3"]), 1)
        self.assertFalse(self.load("run-1/boot-mode.json")["jtag"])
        self.assertEqual(self.board.events, [])

    def test_suite_failure_still_parks_the_cores(self):
        self.board.suite_error = True
        self.assertEqual(regress.main([]), 1)
        self.assertIn("teardown-check", self.board.events)
        self.assertEqual(self.load("run-1/teardown.json")["cpu0_parked"], 1)

    def test_failed_teardown_stops_repeats(self):
        self.board.txgo = 1
        self.assertEqual(regress.main(["--repeats", "3"]), 1)
        self.assertEqual(self.board.events.count("start"), 1)
        self.assertEqual(self.load("run-1/teardown.json")["TXGO"], 1)

    def test_l2_must_be_zero(self):
        self.board.l2 = 2
        self.assertEqual(regress.main([]), 1)
        self.assertEqual(self.load("run-1/teardown.json")["L2"], 2)

    def test_regression_detects_inconsistent_performance(self):
        metrics = regress.metrics(suite_result())
        runs = [{"result": "PASS", "metrics": metrics},
                {"result": "PASS", "metrics": dict(metrics, ui_fps=89)}]
        self.assertFalse(regress.consistency(runs, 2)["pass"])

    def test_regression_bounds_stress_backpressure_jitter(self):
        metrics = regress.metrics(suite_result())
        cases = (((10, 10, 11), True), ((10, 10, 100), False),
                 ((65, 65, 65), False), ((10, 10, 20), False))
        for drops, passes in cases:
            with self.subTest(drops=drops):
                runs = [{"result": "PASS", "metrics": dict(metrics, ws_frames_dropped=value)}
                        for value in drops]
                self.assertEqual(regress.consistency(runs, 3)["pass"], passes)

    def test_regression_rejects_matching_nonzero_gaps_and_drops(self):
        metrics = regress.metrics(suite_result())
        for key in ("seq_gap", "rx_drops", "tx_drops"):
            with self.subTest(metric=key):
                run = {"result": "PASS", "metrics": {**metrics, key: 1}}
                self.assertFalse(regress.consistency([run] * 3, 3)["pass"])

    def mock_network(self, transport):
        replacements = {"http_get": transport.http_get, "tcp_scpi": transport.scpi,
                        "StdlibWsClient": transport.ws, "WaveMonitor": MockMonitor,
                        "abort": transport.abort, "wave": Mock(return_value={"seq": 7})}
        for key, value in replacements.items():
            self.cleanup.enter_context(patch.object(soak, key, value))
        self.cleanup.enter_context(patch.object(soak.socket, "create_connection"))
        self.cleanup.enter_context(patch.object(soak.time, "sleep"))
        self.cleanup.enter_context(patch.object(soak.time, "monotonic",
                                               side_effect=iter(range(10000))))

    def test_soak_four_drills_fps_anomaly_and_ocm_before_teardown(self):
        transport = FaultTransport([100, 94])
        self.mock_network(transport)
        self.assertEqual(soak.main(["--duration-sec", "1", "--interval-sec", "1", "--drills"]), 1)
        timeline = self.load("timeline.json")
        self.assertEqual(list(timeline["drills"]), ["refresh", "slow", "reconnect", "depth"])
        self.assertEqual(timeline["drills"]["refresh"]["frames_per_tab"], [30, 30])
        self.assertEqual(transport.paths.count("/"), 8)
        self.assertEqual(timeline["drills"]["slow"]["ws_drop_delta"], 7)
        self.assertEqual(len(transport.resets), 3)
        self.assertGreaterEqual(len(transport.clients), 5)
        self.assertTrue(timeline["drills"]["reconnect"]["reconnected"])
        self.assertEqual(transport.commands.count("ACQ:MDEPTH 10M"), 3)
        self.assertEqual(timeline["drills"]["depth"]["confirmed_bank_switches"], 6)
        self.assertEqual(timeline["snapshots"][-1]["fps_drift_pct"], -6)
        self.assertEqual(timeline["snapshots"][-1]["ui_fps_summary"]["mean"], 97)
        self.assertIn("exceeds 5%", self.load("incident/trigger.json")["findings"][0])
        self.assertEqual((self.output / "incident/cpu0-ocm.bin").stat().st_size, 128)
        self.assertEqual((self.output / "incident/cpu1-ocm.bin").stat().st_size, 220)
        self.assertLess(self.board.events.index((0x00020080, 220)),
                        self.board.events.index("SYST:TEARDOWN"))

    def test_soak_leak_anomaly_and_readback(self):
        transport = FaultTransport()
        self.mock_network(transport)
        samples = [reading(mem_max=mark) for mark in (1024, 1152, 1280, 1408)]
        with patch.object(soak, "status", side_effect=[reading(), *samples]):
            self.assertEqual(soak.main(["--duration-sec", "3", "--interval-sec", "1"]), 1)
        self.assertIn("Suspected lwIP leak", self.load("incident/trigger.json")["findings"][0])
        self.assertEqual(self.load("incident/ocm-readback.json"), {"errors": {}})

    def test_soak_compares_fps_at_the_same_ws_client_count(self):
        self.mock_network(FaultTransport())
        for second_client_fps, expected_exit in ((63, 0), (55, 1)):
            with self.subTest(second_client_fps=second_client_fps):
                samples = [reading(fps=fps, ws_clients=clients) for fps, clients in
                           ((77, 1), (76, 1), (63, 2), (second_client_fps, 2), (75, 1))]
                with patch.object(soak, "status", side_effect=[reading(), *samples]):
                    self.assertEqual(soak.main(["--duration-sec", "4", "--interval-sec", "1"]), expected_exit)

                timeline = self.load("timeline.json")
                snapshots = timeline["snapshots"]
                baselines = [(sample["baseline_ws_clients"], sample["baseline_fps"]) for sample in snapshots]
                expected_baselines = [(1, 77), (1, 77), (2, 63), (2, 63)]
                if expected_exit == 0:
                    expected_baselines.append((1, 77))
                self.assertEqual(baselines, expected_baselines)
                self.assertAlmostEqual(snapshots[1]["fps_drift_pct"], -100 / 77)
                self.assertEqual(snapshots[2]["fps_drift_pct"], 0)
                note, = timeline["notes"]
                self.assertIn("Multiple WebSocket client counts", note)
                self.assertIn(note, (self.output / "report.md").read_text(encoding="utf-8"))

                if expected_exit == 0:
                    self.assertEqual(timeline["errors"], [])
                    self.assertEqual(snapshots[3]["fps_drift_pct"], 0)
                    self.assertAlmostEqual(snapshots[4]["fps_drift_pct"], -200 / 77)
                    self.assertFalse((self.output / "incident").exists())
                else:
                    self.assertEqual(timeline["errors"], ["UI FPS drift -12.70% exceeds 5%"])
                    self.assertEqual(self.load("incident/trigger.json")["findings"], timeline["errors"])
                    self.assertEqual((self.output / "incident/cpu0-ocm.bin").stat().st_size, 128)
                    self.assertEqual((self.output / "incident/cpu1-ocm.bin").stat().st_size, 220)

    def test_soak_exits_cleanly_with_final_snapshot(self):
        self.mock_network(FaultTransport())
        self.assertEqual(soak.main(["--duration-sec", "5", "--interval-sec", "3"]), 0)
        timeline = self.load("timeline.json")
        self.assertEqual(len(timeline["snapshots"]), 3)
        self.assertEqual(timeline["teardown"]["L2"], 0)
        self.assertFalse((self.output / "incident").exists())

    def test_soak_warms_up_before_fps_baseline_and_interval_counters(self):
        timeline = {"snapshots": [], "drills": {}, "errors": []}
        monitor = MockMonitor(HOST)
        now = 0.0

        def wait(seconds):
            nonlocal now
            now = round(now + seconds, 3)
            return False

        def monitor_snapshot():
            return {"frames": round(now * 60), "seq_gap": 7 if now < 4 else 9,
                    "reconnects": 0, "last_error": None, "unrecoverable_disconnect": None}

        monitor.failed.wait.side_effect = wait
        monitor.snapshot = monitor_snapshot
        with (patch.object(soak, "WaveMonitor", return_value=monitor),
              patch.object(soak, "status", side_effect=lambda host: reading(fps=76 if now >= 3 else 89)),
              patch.object(soak, "depth_status", return_value={"points": 4096}),
              patch.object(soak.time, "monotonic", side_effect=lambda: now)):
            self.assertEqual(soak.collect(HOST, 1, 1, self.output, timeline, warmup_sec=5), [])

        baseline, first_interval = timeline["snapshots"]
        self.assertEqual(baseline["elapsed_sec"], 0)
        self.assertEqual(baseline["cpu0_ui_fps"], 76)
        self.assertEqual(baseline["ws"]["frames"], 180)
        self.assertEqual(baseline["seq_gap"], 0)
        self.assertIsNone(baseline["ws_fps"])
        self.assertEqual(first_interval["elapsed_sec"], 1)
        self.assertEqual(first_interval["ws"]["frames"], 240)
        self.assertEqual(first_interval["seq_gap"], 2)
        self.assertEqual(first_interval["ws_fps"], 60)
        self.assertEqual(first_interval["fps_drift_pct"], 0)

    def test_soak_warmup_fails_fast_on_monitor_disconnect(self):
        monitor = MockMonitor(HOST)
        monitor.failed.wait.return_value = True
        monitor.snapshot = Mock(return_value={"frames": 0, "seq_gap": 0, "last_error": "offline",
                                              "unrecoverable_disconnect": "offline"})
        with patch.object(soak.time, "monotonic", return_value=0):
            with self.assertRaisesRegex(ConnectionError, "offline"):
                soak.warmup_monitor(monitor, 5)

    def test_detectors(self):
        sample = dict(reading(), fps_drift_pct=5, ws={"unrecoverable_disconnect": None})
        self.assertEqual(soak.anomalies([sample]), [])
        self.assertEqual(soak.anomalies([sample] * 4), [])
        self.assertTrue(soak.anomalies([dict(sample, fps_drift_pct=5.1)]))
        self.assertTrue(soak.anomalies([dict(sample, hw_errors=1)]))
        self.assertTrue(soak.anomalies([dict(sample, steady_heap_allocs=1)]))
        self.assertTrue(soak.anomalies([dict(sample, pool_err=1)]))
        self.assertEqual(soak.anomalies([dict(sample, ws_clients=8)]), [])
        self.assertTrue(soak.anomalies([dict(sample, ws_clients=9)]))
        self.assertTrue(soak.anomalies([dict(sample, ws={"unrecoverable_disconnect": "timeout"})]))

    def test_wave_monitor_retries_and_wakes_sampler_on_disconnect(self):
        monitor = soak.WaveMonitor(HOST)
        monitor.stop.wait = Mock()
        with patch.object(soak, "stream", side_effect=ConnectionError("offline")) as connect:
            monitor.receive()
        self.assertEqual(connect.call_count, 3)
        self.assertTrue(monitor.failed.is_set())
        self.assertIn("offline", monitor.snapshot()["unrecoverable_disconnect"])

    def test_duration_guard_and_validation(self):
        invalid = (
            (soak, ["--preset", "8h"]), (soak, ["--preset", "24h"]),
            (soak, ["--duration-sec", "3601"]), (soak, ["--duration-sec", "0"]),
            (soak, ["--interval-sec", "-1"]), (soak, ["--preset", "12h"]),
            (soak, ["--warmup-sec", "-1"]),
            (regress, ["--repeats", "0"]), (regress, ["--host", "--"]),
            (regress, ["--lvgl-source-dir", "."]),
        )
        with contextlib.redirect_stderr(io.StringIO()):
            for module, args in invalid:
                with self.subTest(args=args), self.assertRaises(SystemExit) as exc:
                    module.main(args)
                self.assertEqual(exc.exception.code, 2)
        self.assertEqual(self.board.events, [])
        regress.new_archive.assert_not_called()
        soak.new_archive.assert_not_called()
        for args, duration, warmup_sec in ((["--preset", "1h"], 3600, 5),
                                           (["--preset", "8h", "--allow-unattended-over-1h"], 28800, 5),
                                           (["--preset", "24h", "--allow-unattended-over-1h"], 86400, 5),
                                           (["--preset", "24h", "--duration-sec", "180"], 180, 5),
                                           (["--duration-sec", "180", "--warmup-sec", "0"], 180, 0)):
            with (patch.object(soak, "wait_for_board"),
                  patch.object(soak, "collect", return_value=[]) as collect,
                  patch.object(soak.time, "sleep")):
                self.assertEqual(soak.main(args), 0)
                self.assertEqual(collect.call_args.args[1:3], (duration, 600))
                self.assertEqual(collect.call_args.args[5], warmup_sec)

    def test_markdown_table_format(self):
        self.assertEqual(amp_common.table(["Metric", "Run 1"], [["A | B", None], ["C", 0]]),
                         "| Metric | Run 1 |\n| --- | --- |\n| A \\| B | n/a |\n| C | 0 |")


if __name__ == "__main__":
    unittest.main(verbosity=2)
