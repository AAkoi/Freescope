#!/usr/bin/env python3
"""Run the full AMP hardware suite with a verified teardown after each cycle."""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from amp_common import (
    AmpSession, SUITE, ZYNQ, archive_manifest, command, ipv4, new_archive,
    positive_int, report, table, write_json,
)

# Relative spread from the largest measurement. Exact checks cover deterministic
# outcomes. Throughput and frame rates vary with host and link scheduling.
PERFORMANCE_SPREAD = {"ui_fps": 0.05, "ws_fps": 0.05, "tcp_mbps": 0.10}


def metrics(suite: dict) -> dict:
    http = suite["http_status"]
    ws = suite["ws_and_control"]
    stress = suite["concurrent_stress"]
    stat = dict(field.split("=", 1) for field in suite["syst_stat"].split() if "=" in field)
    counters = ("hw_fcs", "hw_align", "hw_rx_res", "hw_rx_ovr", "hw_tx_urun",
                "rx_drops", "tx_drops", "mem_err", "pbuf_err", "seg_err", "pool_err",
                "steady_heap_allocs", "ws_frames_dropped")
    values = {name: int(stat[name]) for name in counters}
    values.update({
        "ping_ok": suite["ping"]["ok"],
        "ping_count": suite["ping"]["count"],
        "root_gzip_bytes": http["root_gzip_bytes"],
        "ui_fps": http["cpu0_ui_fps"],
        "ui_mean_us": http["cpu0_mean_us"],
        "ui_p95_us": http["cpu0_p95_us"],
        "link_mbps": http["link_mbps"],
        "hw_errors": sum(values[name] for name in counters[:5]),
        "mem_max": int(stat["mem_max"]),
        "ws_frames": ws["frames"],
        "seq_gap": ws["seq_gaps"],
        "ws_fps": ws["ws_fps"],
        "tcp_mbps": stress["tcp_mbps"],
        "tcp_bytes": stress["tcp_bytes"],
        "concurrent_ws_frames": stress["concurrent_ws_frames"],
        "min_stress_ui_fps": min([stress["cpu0_fps_after"], *stress["cpu0_fps_during"]]),
    })
    return values


def consistency(runs: list[dict], expected: int) -> dict:
    if len(runs) != expected or any(run["result"] != "PASS" for run in runs):
        return {"pass": False, "differences": ["One or more cycles failed or did not run"]}
    samples = [run["metrics"] for run in runs]
    differences = []
    for metric, threshold in PERFORMANCE_SPREAD.items():
        values = [sample[metric] for sample in samples]
        if max(values) - min(values) > max(values) * threshold:
            differences.append(f"{metric} spread exceeded {threshold:.0%}: {values}")
    for metric in ("ping_count", "root_gzip_bytes", "link_mbps", "ws_frames", "tcp_bytes",
                   "seq_gap", "rx_drops", "tx_drops"):
        if len({sample[metric] for sample in samples}) != 1:
            differences.append(f"{metric} varied across cycles")
    for metric in ("seq_gap", "rx_drops", "tx_drops"):
        values = [sample[metric] for sample in samples]
        if any(value != 0 for value in values):
            differences.append(f"{metric} must be zero across cycles: {values}")
    backpressure_drops = [sample["ws_frames_dropped"] for sample in samples]
    max_backpressure_drops = max(backpressure_drops)
    drop_spread_limit = max(5, max_backpressure_drops * 0.25)
    if max_backpressure_drops > 64:
        differences.append(f"ws_frames_dropped exceeded maximum 64: {backpressure_drops}")
    if max(backpressure_drops) - min(backpressure_drops) > drop_spread_limit:
        differences.append(
            f"ws_frames_dropped jitter exceeded {drop_spread_limit:g}: {backpressure_drops}"
        )
    return {"pass": not differences, "differences": differences}


def run_cycle(host: str, archive: Path, index: int) -> dict:
    output = archive / f"run-{index}"
    output.mkdir()
    session = AmpSession(host, output)
    run = {"run": index, "result": "FAIL", "metrics": {}, "errors": []}
    try:
        session.start()
        command([sys.executable, str(SUITE), "--host", host, "--no-teardown",
                 "--output-json", str(output / "suite.json")], output / "suite.log", 180)
        run["metrics"] = metrics(json.loads((output / "suite.json").read_text(encoding="utf-8")))
        for key in ("hw_errors", "steady_heap_allocs", "mem_err", "pbuf_err", "seg_err", "pool_err"):
            if run["metrics"][key]:
                run["errors"].append(f"{key}={run['metrics'][key]}")
    except (Exception, KeyboardInterrupt) as exc:
        run["errors"].append(f"{type(exc).__name__}: {exc}")
        run["stop"] = isinstance(exc, KeyboardInterrupt) or not session.needs_teardown
    finally:
        if session.needs_teardown:
            try:
                run["teardown"] = session.teardown()
            except (Exception, KeyboardInterrupt) as exc:
                run["errors"].append(f"Teardown {type(exc).__name__}: {exc}")
                run["stop"] = True
    if not run["errors"]:
        run["result"] = "PASS"
    return run


def render(archive: Path, summary: dict) -> None:
    runs = summary["runs"]
    columns = [
        ("Result", lambda run: run["result"]),
        ("ICMP packets", lambda run: run["metrics"].get("ping_count")),
        ("HTTP gzip (B)", lambda run: run["metrics"].get("root_gzip_bytes")),
        ("CPU0 UI FPS", lambda run: run["metrics"].get("ui_fps")),
        ("CPU0 mean / p95 (us)", lambda run: (
            f"{run['metrics']['ui_mean_us']} / {run['metrics']['ui_p95_us']}" if run["metrics"] else None
        )),
        ("WS FPS", lambda run: run["metrics"].get("ws_fps")),
        ("WS frames / sequence gaps", lambda run: (
            f"{run['metrics']['ws_frames']} / {run['metrics']['seq_gap']}" if run["metrics"] else None
        )),
        ("WS backpressure drops (stress)", lambda run: run["metrics"].get("ws_frames_dropped")),
        ("TCP concurrent (Mbps)", lambda run: run["metrics"].get("tcp_mbps")),
        ("Minimum concurrent UI FPS", lambda run: run["metrics"].get("min_stress_ui_fps")),
        ("lwIP memory high-water (B)", lambda run: run["metrics"].get("mem_max")),
        ("Hardware errors", lambda run: run["metrics"].get("hw_errors")),
        ("Steady heap allocations", lambda run: run["metrics"].get("steady_heap_allocs")),
        ("Dual-core teardown", lambda run: "PASS" if run.get("teardown") else None),
    ]
    headers = ["Metric", *(f"Run {run['run']}" for run in runs)]
    rows = [[label, *(value(run) for run in runs)] for label, value in columns]
    notes = [*summary["errors"], *summary["consistency"]["differences"]]
    for run in runs:
        notes.extend(f"Run {run['run']} {error}" for error in run["errors"])
    report(archive, "AMP hardware regression", summary["result"], table(headers, rows),
           "\n".join(f"- {note}" for note in notes))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=ipv4, default="192.168.2.1")
    parser.add_argument("--repeats", type=positive_int, default=1)
    parser.add_argument("--build", action="store_true", help="build AMP images before running")
    parser.add_argument("--lvgl-source-dir", type=Path, help="pass -LvglSourceDir to the AMP build")
    args = parser.parse_args(argv)
    if args.lvgl_source_dir and not args.build:
        parser.error("--lvgl-source-dir requires --build")

    archive = new_archive()
    summary = {"host": args.host, "repeats": args.repeats, "runs": [], "errors": []}
    try:
        if args.build:
            build = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                     str(ZYNQ / "scripts" / "build_amp.ps1"), "-WarningsAsErrors"]
            if args.lvgl_source_dir:
                build.extend(["-LvglSourceDir", str(args.lvgl_source_dir.resolve())])
            command(build, archive / "build.log", 1200)
        summary["sha256"] = archive_manifest(archive)
        for index in range(1, args.repeats + 1):
            run = run_cycle(args.host, archive, index)
            summary["runs"].append(run)
            write_json(archive / "summary.json", summary)
            if run.get("stop"):
                break
    except (Exception, KeyboardInterrupt) as exc:
        summary["errors"].append(f"{type(exc).__name__}: {exc}")

    summary["consistency"] = consistency(summary["runs"], args.repeats)
    summary["result"] = "PASS" if summary["consistency"]["pass"] and not summary["errors"] else "FAIL"
    write_json(archive / "summary.json", summary)
    render(archive, summary)
    print(summary["result"])
    return int(summary["result"] != "PASS")


if __name__ == "__main__":
    raise SystemExit(main())
