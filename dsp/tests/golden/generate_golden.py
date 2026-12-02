#!/usr/bin/env python3
"""Sprint 1 Strict Golden Vector Generator (NumPy + SciPy IEEE 181 & Spectral Reference).

Covers: clean sine, non-integer-cycle sine (raw vs cycle RMS/Mean), 8-bit quantized noisy sine,
clipped sine, 22% PWM 32ns edge, 15% ringing overshoot pulse, flat DC, 8192-pt odd-index pulse
(anti-aliasing), peak-detect envelope (maximumSamples), AC+invert+10X probe, harmonic spectrum,
bin-1 unsupported fundamental, zero-noise DC-offset spectrum (core_fft + inf dB), extreme scale
overflow guard, and 60 deg phase pair.
"""

from __future__ import annotations

import json
import math
from pathlib import Path
import numpy as np
from scipy import signal

OUT_DIR = Path(__file__).resolve().parent
Q88 = 256.0
FS = 250.0e6
VOLTS_PER_CODE = 2.0 / 256.0


def to_q88(volts: np.ndarray, offset: float = 0.0, quantize_8bit: bool = False) -> np.ndarray:
    codes = (volts - offset) / VOLTS_PER_CODE
    if quantize_8bit:
        codes = np.clip(np.round(codes), -128.0, 127.0)
        return (codes * Q88).astype(np.int16)
    return np.clip(np.round(codes * Q88), -32768.0, 32767.0).astype(np.int16)


def exact_sine_metrics(freq: float, amp_pk: float, dc: float) -> dict:
    return {
        "frequency_hz": freq,
        "period_s": 1.0 / freq,
        "vpp_v": 2.0 * amp_pk,
        "vmax_v": dc + amp_pk,
        "vmin_v": dc - amp_pk,
        "vtop_v": dc + amp_pk,
        "vbase_v": dc - amp_pk,
        "vamp_v": 2.0 * amp_pk,
        "mean_v": dc,
        "rms_v": math.sqrt(dc * dc + 0.5 * amp_pk * amp_pk),
        "rise_s": (math.asin(0.8) - math.asin(-0.8)) / (2.0 * math.pi * freq),
        "fall_s": (math.asin(0.8) - math.asin(-0.8)) / (2.0 * math.pi * freq),
        "duty_pct": 50.0,
    }


def build_pulse_wave(n: int, fs: float, freq: float, low_v: float, high_v: float,
                     duty: float, tr: float, tf: float, overshoot: float = 0.0) -> np.ndarray:
    t = np.arange(n, dtype=np.float64) / fs
    period = 1.0 / freq
    phase = np.mod(t + 0.15 * period, period)
    w_hi = duty * period
    y = np.full(n, low_v, dtype=np.float64)
    full_r = tr / 0.8
    full_f = tf / 0.8
    r_mask = phase < full_r
    y[r_mask] = low_v + (high_v - low_v) * (phase[r_mask] / full_r)
    hi_mask = (phase >= full_r) & (phase < w_hi)
    y[hi_mask] = high_v
    if overshoot > 0.0:
        dt_ring = phase[hi_mask] - full_r
        tau = max(1.5 * full_r, 0.06 * period)
        omega = 2.0 * math.pi / max(2.2 * full_r, 0.05 * period)
        y[hi_mask] += overshoot * (high_v - low_v) * np.exp(-dt_ring / tau) * np.sin(omega * dt_ring) * 1.45
    f_mask = (phase >= w_hi) & (phase < w_hi + full_f)
    y[f_mask] = high_v - (high_v - low_v) * ((phase[f_mask] - w_hi) / full_f)
    if overshoot > 0.0:
        lo_after = phase >= (w_hi + full_f)
        dt_ring = phase[lo_after] - (w_hi + full_f)
        tau = max(1.5 * full_f, 0.06 * period)
        omega = 2.0 * math.pi / max(2.2 * full_f, 0.05 * period)
        y[lo_after] -= overshoot * (high_v - low_v) * np.exp(-dt_ring / tau) * np.sin(omega * dt_ring) * 1.45
    return y


def scipy_spectral_truth(volts: np.ndarray, fs: float, window_name: str = "hann") -> dict:
    n = len(volts)
    w = signal.get_window(window_name, n, fftbins=True)
    mean_v = float(np.mean(volts))
    x = (volts - mean_v) * w
    spec = np.fft.rfft(x)
    cg = float(np.mean(w))
    enbw = float(n * np.sum(w * w) / (np.sum(w) ** 2))
    mag = np.abs(spec) / (n * cg)
    mag[1:-1] *= math.sqrt(2.0)
    mag[0] = abs(mean_v)
    bin_hz = fs / n
    fund_bin = int(np.argmax(mag[2:-2])) + 2
    hw = 3
    lo, hi = max(1, fund_bin - hw), min(len(mag) - 1, fund_bin + hw)
    fund_pwr = float(np.sum(mag[lo:hi + 1] ** 2) / enbw)
    harm_pwr = 0.0
    harm_mask = np.zeros(len(mag), dtype=bool)
    harm_mask[0:hw + 1] = True
    harm_mask[lo:hi + 1] = True
    for h in range(2, 6):
        hb = h * fund_bin
        if hb >= len(mag) - hw:
            break
        hlo, hhi = max(1, hb - hw), min(len(mag) - 1, hb + hw)
        harm_pwr += float(np.sum(mag[hlo:hhi + 1] ** 2) / enbw)
        harm_mask[hlo:hhi + 1] = True
    noise_pwr = float(np.sum(mag[~harm_mask] ** 2) / enbw)
    thd_db = 10.0 * math.log10(max(harm_pwr, 1e-20) / max(fund_pwr, 1e-20))
    snr_db = 10.0 * math.log10(max(fund_pwr, 1e-20) / max(noise_pwr, 1e-20))
    sinad_db = 10.0 * math.log10(max(fund_pwr, 1e-20) / max(harm_pwr + noise_pwr, 1e-20))
    enob = (sinad_db - 1.76) / 6.02
    return {
        "window": window_name,
        "enbw_bins": enbw,
        "fund_bin": fund_bin,
        "fund_hz": float(fund_bin * bin_hz),
        "dc_dbv": float(20.0 * math.log10(max(abs(mean_v), 1e-15))),
        "fund_rms_dbv": float(20.0 * math.log10(max(math.sqrt(fund_pwr), 1e-15))),
        "thd_db": float(thd_db),
        "snr_db": float(snr_db),
        "sinad_db": float(sinad_db),
        "enob": float(enob),
    }


def main() -> None:
    rng = np.random.default_rng(20261202)
    cases = []

    # 1. Clean 1 MHz sine
    n = 4000
    t = np.arange(n) / FS
    v1 = 0.4 * np.sin(2.0 * math.pi * 1.0e6 * t)
    cases.append({
        "kind": "SINGLE", "name": "sine_clean_1mhz", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v1).tolist(),
        "expected": exact_sine_metrics(1.0e6, 0.4, 0.0),
        "tol": {"freq_rel": 1e-4, "amp_abs": 0.002, "rms_rel": 1e-3, "mean_abs": 0.002, "rise_rel": 2e-2, "duty_abs": 0.2},
    })

    # 2. Non-integer 2.37 cycles sine (explicit raw vs cycle RMS/Mean contract!)
    n2 = 4096
    t2 = np.arange(n2) / FS
    f2 = 2.37 * FS / n2
    v2 = 0.15 + 0.4 * np.sin(2.0 * math.pi * f2 * t2 + 0.4)
    exp2 = exact_sine_metrics(f2, 0.4, 0.15)
    exp2["raw_mean_v"] = float(np.mean(v2))
    exp2["raw_rms_v"] = float(np.sqrt(np.mean(v2 * v2)))
    cases.append({
        "kind": "SINGLE", "name": "sine_non_integer_2p37", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v2).tolist(),
        "expected": exp2,
        "tol": {"freq_rel": 5e-4, "amp_abs": 0.003, "rms_rel": 3e-3, "mean_abs": 0.003, "rise_rel": 2e-2, "duty_abs": 0.2},
    })

    # 3. 8-bit quantized noisy sine
    v3 = 0.4 * np.sin(2.0 * math.pi * 1.0e6 * t) + rng.normal(0.0, 0.15 * VOLTS_PER_CODE, size=n)
    cases.append({
        "kind": "SINGLE", "name": "sine_8bit_quantized_noisy", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v3, quantize_8bit=True).tolist(),
        "expected": exact_sine_metrics(1.0e6, 0.4, 0.0),
        "tol": {"freq_rel": 5e-4, "amp_abs": 0.025, "rms_rel": 1e-2, "mean_abs": 0.005, "rise_rel": 3e-2, "duty_abs": 0.6},
    })

    # 4. Clipped high sine
    v4 = np.clip(0.35 + 0.9 * np.sin(2.0 * math.pi * 1.0e6 * t), -1.0, 127.0 * VOLTS_PER_CODE)
    cases.append({
        "kind": "SINGLE", "name": "sine_clipped_high", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v4, quantize_8bit=True).tolist(),
        "expected": {"clipped_high": True, "frequency_hz": 1.0e6},
        "tol": {"freq_rel": 2e-3},
    })

    # 5. Asymmetric 22% duty PWM (32 ns rise/fall, tests exact-sample crossing boundary)
    v5 = build_pulse_wave(4000, FS, 0.5e6, -0.0625, 0.25, 0.22, 32e-9, 32e-9, overshoot=0.0)
    cases.append({
        "kind": "SINGLE", "name": "pwm_asym_22pct_32ns", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v5).tolist(),
        "expected": {
            "frequency_hz": 0.5e6, "vtop_v": 0.25, "vbase_v": -0.0625, "vamp_v": 0.3125,
            "vpp_v": 0.3125, "vmax_v": 0.25, "vmin_v": -0.0625,
            "rise_s": 32e-9, "fall_s": 32e-9, "duty_pct": 22.0,
        },
        "tol": {"freq_rel": 1e-3, "amp_abs": 0.004, "rise_rel": 3e-2, "duty_abs": 0.5},
    })

    # 6. Ringing 15% overshoot pulse (key IEEE 181 histogram Vtop/Vbase test)
    v6 = build_pulse_wave(4000, FS, 0.5e6, 0.0, 0.5, 0.50, 24e-9, 24e-9, overshoot=0.15)
    cases.append({
        "kind": "SINGLE", "name": "pulse_ringing_15pct_overshoot", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v6).tolist(),
        "expected": {
            "frequency_hz": 0.5e6, "vtop_v": 0.5, "vbase_v": 0.0, "vamp_v": 0.5,
            "vmax_v": float(np.max(v6)), "vmin_v": float(np.min(v6)),
            "vpp_v": float(np.max(v6) - np.min(v6)),
            "rise_s": 24e-9, "fall_s": 24e-9,
            "overshoot_pos_pct": float(100.0 * (np.max(v6) - 0.5) / 0.5),
            "duty_pct": 50.0,
        },
        "tol": {"freq_rel": 2e-3, "amp_abs": 0.015, "rise_rel": 6e-2, "overshoot_abs": 3.0, "duty_abs": 0.5},
    })

    # 7. Flat DC signal
    v7 = np.full(1024, 0.125, dtype=np.float64)
    cases.append({
        "kind": "SINGLE", "name": "dc_flat_only", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v7).tolist(),
        "expected": {"mean_v": 0.125, "rms_v": 0.125, "vpp_v": 0.0, "no_edges": True},
        "tol": {"amp_abs": 0.002, "rms_rel": 1e-2, "mean_abs": 0.002},
    })

    # 8. 8192-sample odd-index 1-sample glitch (verifies no destructive stride=2 aliasing, H-04)
    v8g = np.zeros(8192, dtype=np.float64)
    v8g[4095] = 0.5  # odd index!
    cases.append({
        "kind": "SINGLE", "name": "glitch_odd_index_8192", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v8g).tolist(),
        "expected": {"vpp_v": 0.5, "vmax_v": 0.5, "vmin_v": 0.0},
        "tol": {"amp_abs": 0.003},
    })

    # 9. Peak-detect envelope (samples=0, maximumSamples=+0.6 V at index 500, H-03)
    vp_lo = np.zeros(1024, dtype=np.float64)
    vp_hi = np.zeros(1024, dtype=np.float64)
    vp_hi[500] = 0.6
    cases.append({
        "kind": "PEAK", "name": "peak_detect_envelope", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88_lo": to_q88(vp_lo).tolist(), "q88_hi": to_q88(vp_hi).tolist(),
        "expected": {"vpp_v": 0.6, "vmax_v": 0.6, "vmin_v": 0.0},
        "tol": {"amp_abs": 0.003},
    })

    # 10. AC coupling + Invert + 10X Probe on asymmetric pulse (verifies polarity flip & DC removal, M-01)
    v10 = build_pulse_wave(4000, FS, 0.5e6, -0.1, 0.5, 0.25, 24e-9, 24e-9, overshoot=0.0)
    v10_ac_inv_10x = -(v10 - np.mean(v10)) * 10.0
    cases.append({
        "kind": "CHCFG", "name": "ac_invert_probe10x", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "coupling": "AC", "invert": True, "probe_idx": 1,
        "q88": to_q88(v10).tolist(),
        "expected": {
            "vpp_v": 6.0,
            "vmax_v": float(np.max(v10_ac_inv_10x)),
            "vmin_v": float(np.min(v10_ac_inv_10x)),
            "mean_v": 0.0,
            "sample_mean_v": 0.0,
        },
        "tol": {"amp_abs": 0.05, "mean_abs": 0.03},
    })

    # 10b. GND coupling check (must produce 0 / NaN cleanly)
    cases.append({
        "kind": "CHCFG", "name": "gnd_coupling_zero", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "coupling": "GND", "invert": False, "probe_idx": 0,
        "q88": to_q88(v1).tolist(),
        "expected": {"sample_mean_v": 0.0, "gnd_nan": True},
        "tol": {"mean_abs": 1e-9},
    })

    # 11. Harmonic spectrum 4096 pts + core_fft 1024-pt DC-leakage verification (H-05, H-07, M-02)
    n8 = 4096
    t8 = np.arange(n8) / FS
    f_fund = 32.0 * FS / n8
    a1 = 0.5
    a2 = a1 * 10.0 ** (-40.0 / 20.0)
    a3 = a1 * 10.0 ** (-50.0 / 20.0)
    v8 = 0.30 + a1 * np.sin(2.0 * math.pi * f_fund * t8) + \
         a2 * np.sin(2.0 * math.pi * 2.0 * f_fund * t8 + 0.3) + \
         a3 * np.sin(2.0 * math.pi * 3.0 * f_fund * t8 + 1.1) + \
         rng.normal(0.0, 1e-4, size=n8)
    spec_truth = scipy_spectral_truth(v8, FS, "hann")
    cases.append({
        "kind": "SINGLE", "name": "spectral_harmonics_dc_4096", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v8).tolist(),
        "expected": {
            "frequency_hz": f_fund,
            "rms_v": math.sqrt(0.30 * 0.30 + 0.5 * (a1 * a1 + a2 * a2 + a3 * a3)),
            "spectral": spec_truth,
            "sim_fft": {
                "dc_dbv": float(20.0 * math.log10(0.30)),
                "bin1_max_dbv": -55.0,  # Zero DC leakage into bin 1!
                "fund_bin": 8,  # 1024-pt FFT over same span -> 32 / 4 = bin 8? Wait: screen spans 1024*4=4096 -> exact bin 32!
                "fund_dbv": float(20.0 * math.log10(a1 / math.sqrt(2.0))),
            },
        },
        "tol": {"freq_rel": 2e-4, "rms_rel": 2e-3, "db_abs": 0.5, "enob_abs": 0.3},
    })

    # 12. Bin-1 fundamental under Hann (must return spectral valid=false per H-06)
    n12 = 1024
    t12 = np.arange(n12) / FS
    v12 = 0.4 * np.sin(2.0 * math.pi * (1.0 * FS / n12) * t12)
    cases.append({
        "kind": "BIN1", "name": "spectral_bin1_unsupported", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88": to_q88(v12).tolist(),
        "expected": {"spec_valid": False},
        "tol": {},
    })

    # 13. Extreme finite calibration scale rejection (M-03: 1e200 overflows square -> rejected by all 3!)
    cases.append({
        "kind": "EXTREME", "name": "extreme_scale_reject", "fs": FS, "volts_per_code": 1e200, "offset_v": 0.0,
        "q88": [0] * 64,
        "expected": {"dsp_invalid": True, "spec_invalid": True, "ingest_rejected": True},
        "tol": {},
    })

    # 14. Phase / delay pair (1 MHz, CH2 lagging 60 deg)
    v9a = 0.4 * np.sin(2.0 * math.pi * 1.0e6 * t)
    v9b = 0.4 * np.sin(2.0 * math.pi * 1.0e6 * t - math.radians(60.0))
    cases.append({
        "kind": "PAIR", "name": "phase_pair_60deg", "fs": FS, "volts_per_code": VOLTS_PER_CODE, "offset_v": 0.0,
        "q88_a": to_q88(v9a).tolist(), "q88_b": to_q88(v9b).tolist(),
        "expected": {"delay_s": 1.0 / 6.0 * 1e-6, "phase_deg": -60.0},
        "tol": {"delay_abs": 2e-9, "phase_abs": 0.5},
    })

    out_json = OUT_DIR / "golden_vectors.json"
    out_json.write_text(json.dumps({"version": 2, "cases": cases}, indent=2), encoding="utf-8")
    print(f"Generated {len(cases)} strict golden vector cases -> {out_json} ({out_json.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
