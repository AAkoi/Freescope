#!/usr/bin/env python3
"""Strict Sprint 1 Golden Verifier: builds & runs run_golden_eval against golden_vectors.json.
Fails on ANY missing expected field, checks BOTH dsp:: and ScopeModel (including Vtop/Vbase,
raw vs cycle RMS/Mean, peak-detect envelope, AC+invert+10X, bin-1 invalid, extreme scale guard,
and ScopeModel calculateFft DC-leakage & fundamental accuracy)."""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
GOLDEN_DIR = Path(__file__).resolve().parent
EXE = ROOT / "tmp" / "golden_eval.exe"


def build_eval() -> None:
    EXE.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        os.environ.get("CXX") or "g++", "-std=c++17", "-O2",
        f"-I{ROOT / 'dsp' / 'src'}",
        f"-I{ROOT / 'simulator' / 'src'}",
        str(GOLDEN_DIR / "run_golden_eval.cpp"),
        str(ROOT / "dsp" / "src" / "measurements.cpp"),
        str(ROOT / "dsp" / "src" / "spectrum.cpp"),
        *(str(path) for path in sorted((ROOT / "simulator" / "src").glob("scope_model*.cpp"))),
        str(ROOT / "simulator" / "src" / "scope_dialog.cpp"),
        str(ROOT / "simulator" / "src" / "scope_format.cpp"),
        str(ROOT / "simulator" / "src" / "core_fft.cpp"),
        str(ROOT / "simulator" / "src" / "core_storage.cpp"),
        str(ROOT / "simulator" / "src" / "core_bus.cpp"),
        *(str(path) for path in sorted((ROOT / "dsp" / "src").glob("protocol_*.cpp"))),
        "-o", str(EXE),
    ]
    subprocess.run(cmd, check=True)


def check_val(got, exp, rel=None, abs_tol=None) -> tuple[bool, str]:
    if got is None:
        return False, f"MISSING/NULL (exp {exp:.6g})"
    if isinstance(got, str):
        if got in ("inf", "-inf") and str(exp) == got:
            return True, f"{got} == {exp}"
        return False, f"{got} vs {exp}"
    err = abs(got - exp)
    if rel is not None:
        r = err / max(abs(exp), 1e-18)
        return r <= rel, f"{got:.6g} vs {exp:.6g} (rel={r*100:.3f}%)"
    tol = abs_tol if abs_tol is not None else 1e-3
    return err <= tol, f"{got:.6g} vs {exp:.6g} (abs={err:.4g})"


def main() -> int:
    build_eval()
    data = json.loads((GOLDEN_DIR / "golden_vectors.json").read_text(encoding="utf-8"))
    lines = []
    for c in data["cases"]:
        k = c["kind"]
        if k in ("SINGLE", "BIN1", "EXTREME"):
            q = c["q88"]
            lines.append(f"{k} {c['name']} {c['fs']} {c['volts_per_code']} {c['offset_v']} {len(q)} " + " ".join(map(str, q)))
        elif k == "PEAK":
            lo, hi = c["q88_lo"], c["q88_hi"]
            lines.append(f"PEAK {c['name']} {c['fs']} {c['volts_per_code']} {c['offset_v']} {len(lo)} " + " ".join(map(str, lo)) + " " + " ".join(map(str, hi)))
        elif k == "CHCFG":
            q = c["q88"]
            lines.append(f"CHCFG {c['name']} {c['fs']} {c['volts_per_code']} {c['offset_v']} {len(q)} {c['coupling']} {1 if c['invert'] else 0} {c['probe_idx']} " + " ".join(map(str, q)))
        elif k == "PAIR":
            qa, qb = c["q88_a"], c["q88_b"]
            lines.append(f"PAIR {c['name']} {c['fs']} {c['volts_per_code']} {c['offset_v']} {len(qa)} " + " ".join(map(str, qa)) + " " + " ".join(map(str, qb)))

    proc = subprocess.run([str(EXE)], input="\n".join(lines) + "\n", text=True, capture_output=True, check=True)
    out = json.loads(proc.stdout)
    by_name = {r["name"]: r for r in out["results"]}

    fails = 0
    total = 0

    def rec(case: str, eng: str, metric: str, ok: bool, det: str) -> None:
        nonlocal fails, total
        total += 1
        if not ok:
            fails += 1
        print(f"{case:<30} {eng:<12} {metric:<18} {'PASS' if ok else 'FAIL':<6} {det}")

    print(f"{'Case':<30} {'Engine':<12} {'Metric':<18} {'Status':<6} Detail")
    print("-" * 108)
    for c in data["cases"]:
        name, kind, exp, tol = c["name"], c["kind"], c["expected"], c["tol"]
        r = by_name[name]
        if kind == "PAIR":
            for k, tkey in [("delay_s", "delay_abs"), ("phase_deg", "phase_abs")]:
                ok, det = check_val(r["pair"].get(k), exp[k], abs_tol=tol[tkey])
                rec(name, "dsp::pair", k, ok, det)
            continue
        if kind == "BIN1":
            rec(name, "dsp::spec", "spec_valid", r.get("spec_valid") == exp["spec_valid"], f"got={r.get('spec_valid')} exp={exp['spec_valid']}")
            continue
        if kind == "EXTREME":
            rec(name, "dsp", "dsp_invalid", r.get("dsp_invalid") == exp["dsp_invalid"], f"got={r.get('dsp_invalid')}")
            rec(name, "dsp::spec", "spec_invalid", r.get("spec_invalid") == exp["spec_invalid"], f"got={r.get('spec_invalid')}")
            rec(name, "ScopeModel", "ingest_rejected", r.get("ingest_rejected") == exp["ingest_rejected"], f"got={r.get('ingest_rejected')}")
            continue
        if kind in ("PEAK", "CHCFG"):
            sm_m = r["scope_model"]
            if exp.get("gnd_nan"):
                rec(name, "ScopeModel", "gnd_vpp_null", sm_m.get("vpp_v") is None, f"vpp={sm_m.get('vpp_v')}")
            for k, rtk, atk in [("vpp_v", None, "amp_abs"), ("vmax_v", None, "amp_abs"), ("vmin_v", None, "amp_abs"),
                                ("rms_v", "rms_rel", None), ("mean_v", None, "mean_abs"), ("sample_mean_v", None, "mean_abs")]:
                if k in exp:
                    ok, det = check_val(sm_m.get(k), exp[k], rel=tol.get(rtk) if rtk else None, abs_tol=tol.get(atk) if atk else None)
                    rec(name, "ScopeModel", k, ok, det)
            continue

        dsp_m, sm_m = r["dsp"], r["scope_model"]
        print(f"[timing] {name}: dsp::measure={r['dsp_us']:.1f} us, dsp::spectrum={r['spec_us']:.1f} us")
        if exp.get("clipped_high"):
            rec(name, "dsp", "ClippedHigh", (dsp_m["flags"] & 1) != 0, f"flags={dsp_m['flags']}")
        if exp.get("no_edges"):
            rec(name, "dsp", "NoEdges", dsp_m.get("frequency_hz") is None, f"freq={dsp_m.get('frequency_hz')}")
            rec(name, "ScopeModel", "NoEdges", sm_m.get("frequency_hz") is None, f"freq={sm_m.get('frequency_hz')}")

        checks = [
            ("frequency_hz", "freq_rel", None, True),
            ("vpp_v", None, "amp_abs", True),
            ("vmax_v", None, "amp_abs", True),
            ("vmin_v", None, "amp_abs", True),
            ("vamp_v", None, "amp_abs", True),
            ("vtop_v", None, "amp_abs", True),
            ("vbase_v", None, "amp_abs", True),
            ("rms_v", "rms_rel", None, True),
            ("mean_v", None, "mean_abs", True),
            ("raw_rms_v", "rms_rel", None, True),
            ("raw_mean_v", None, "mean_abs", True),
            ("rise_s", "rise_rel", None, True),
            ("fall_s", "rise_rel", None, True),
            ("duty_pct", None, "duty_abs", True),
            ("overshoot_pos_pct", None, "overshoot_abs", False),
        ]
        for k, rtk, atk, check_sm in checks:
            if k not in exp:
                continue
            rtol = tol.get(rtk) if rtk else None
            atol = tol.get(atk) if atk else None
            ok, det = check_val(dsp_m.get(k), exp[k], rel=rtol, abs_tol=atol)
            rec(name, "dsp", k, ok, det)
            if check_sm:
                ok2, det2 = check_val(sm_m.get(k), exp[k], rel=rtol, abs_tol=atol)
                rec(name, "ScopeModel", k, ok2, det2)

        if "spectral" in exp:
            sp_exp = exp["spectral"]
            sp_got = r.get("spectrum") or {}
            for k, rtk, atk in [("fund_hz", "freq_rel", None), ("fund_rms_dbv", None, "db_abs"),
                                ("thd_db", None, "db_abs"), ("snr_db", None, "db_abs"),
                                ("sinad_db", None, "db_abs"), ("enob", None, "enob_abs")]:
                ok, det = check_val(sp_got.get(k), sp_exp[k], rel=tol.get(rtk) if rtk else None, abs_tol=tol.get(atk) if atk else None)
                rec(name, "dsp::spec", k, ok, det)
        if "sim_fft" in exp:
            sf_exp = exp["sim_fft"]
            sf_got = r.get("sim_fft") or {}
            ok_dc, det_dc = check_val(sf_got.get("dc_dbv"), sf_exp["dc_dbv"], abs_tol=tol["db_abs"])
            rec(name, "sim::fft", "dc_dbv", ok_dc, det_dc)
            b1 = sf_got.get("bin1_dbv")
            ok_b1 = b1 is not None and b1 <= sf_exp["bin1_max_dbv"]
            rec(name, "sim::fft", "bin1_dc_leak", ok_b1, f"{b1} <= {sf_exp['bin1_max_dbv']} dBV")
            ok_f, det_f = check_val(sf_got.get("fund_dbv"), sf_exp["fund_dbv"], abs_tol=tol["db_abs"])
            rec(name, "sim::fft", "fund_dbv", ok_f, det_f)

    print("-" * 108)
    print(f"STRICT GOLDEN SUMMARY: {total - fails}/{total} PASSED, {fails} FAILED")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
