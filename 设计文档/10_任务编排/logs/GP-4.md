# GP-4 hardware regression and soak

## 2026-12-03

- Implemented the standard-library regression and soak tools, shared lifecycle
  checks, report template, and operator instructions in `tools/hw/`.
- The host AMP IPC and deep-memory tests and ARM build with
  `-WarningsAsErrors` passed. The worktree had no default LVGL source checkout,
  so the build used
  `G:/Freescope/simulator/build-pc2/_deps/lvgl-src` as a read-only dependency.
  The manifest and images are in the ignored `zynq/build/amp/` directory.
  The existing loader's manifest verifier accepted all five image hashes.
- Offline verification passed. `python tools/hw/test_hw_tools.py` passed
  all 13 tests, including three mocked regression cycles, all four drills,
  the duration guard, FPS and leak anomalies, and pre-teardown OCM capture.
  The requested `py_compile` and both `--help` checks passed.
- Repeatability uses 5% UI and WS FPS spread and 10% TCP throughput spread.
  The existing firmware exposes lwIP high-water and allocation error counters.
  Leak detection flags sustained high-water growth. The depth drill derives
  a lower bound on bank switches from completed depth changes.
- Live silicon execution & independent cross-audit (2026-12-03):
  - **Verdict**: **PASS (`0 Blocker / 0 High / 0 Medium / 0 Low`)**
  - **Offline unit suite**: `python tools/hw/test_hw_tools.py` **19/19 PASS**; `py_compile` PASS; safety audit verified volatile PS RAM only, `BOOT_MODE & 0xF == 0` guard, `>1 h` unattended soak guard (`--allow-unattended-over-1h`), zero QSPI/SD/EEPROM/eFuse writes, zero PL bitstream downloads, zero CORE-locked file edits.
  - **Image SHA-256**: `amp_cpu0_ui.elf` `1cfb54f0...`, `amp_cpu1_net.elf` `338aca1f...`, `ps_init.elf` `9ddab0d0...`.
  - **Live 3x Repeatable Regression (`python tools/hw/regress.py --repeats 3`, archive `20261203-122938`)**: **PASS**
    - `CPU0 UI FPS`: `91 / 91 / 91` (mean `10931 / 10930 / 10926 us`, p95 `11525 / 11512 / 11459 us`)
    - `WS FPS`: `57.20 / 56.88 / 56.58` (`160 / 0` seq gaps all 3 runs; stress backpressure drops `12 / 8 / 13`)
    - `TCP concurrent`: `554.62 / 572.36 / 572.36 Mbps` (min concurrent UI FPS `146 / 142 / 145`)
    - `hw_errors = 0`, `steady_heap_allocs = 0`, `rx/tx_drops = 0`, `mem/pbuf/seg/pool_err = 0`, Dual-core teardown `PASS / PASS / PASS` (`cpu0_parked=1, cpu1_parked=1, L2=0, TXGO=0`).
  - **Live 180 s Soak + 4 Fault Drills (`python tools/hw/soak.py --duration-sec 180 --interval-sec 30 --drills`, archive `soak-20261203-125616`)**: **PASS**
    - 7 snapshots over `180.031 s` (`10,972` verified WS frames, `59.94 FPS`, `0` seq gaps)
    - `CPU0 UI FPS`: `76.71` mean / `76` min / `77` max (max drift `1.30%` <= `5%`)
    - `mem_max = 3360 B` flat across all 7 snapshots (`0` leak), `hw_errors = 0`, `steady_heap_allocs = 0`, `rx/tx_drops = 0`, `mem/pbuf/seg/pool_err = 0`
    - All 4 fault drills PASS (`refresh`, `slow` drop_delta=`65`, `reconnect`, `depth` `6` confirmed bank switches `64K <-> 10M` -> `4096`), Dual-core teardown `PASS`.
    - Pre-teardown OCM incident capture (`cpu0-ocm.bin` 128 B + `cpu1-ocm.bin` 220 B) also verified with `0` errors on earlier live anomaly runs.
  - Note: 1 h / 8 h / 24 h presets are ready (`--preset 1h|8h|24h`, with `--allow-unattended-over-1h` safety guard for `> 1 h` unattended runs pending explicit user scheduling).
