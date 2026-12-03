# AMP hardware regression and soak

Run these commands from the Freescope worktree on the Windows host wired to the
Zynq-7020 board. Python 3 uses only the standard library. Live execution uses
the same native JTAG and OpenOCD installation as `zynq/scripts/run_amp_hardware.py`.
Hold the project's exclusive `HW.lock` and complete the independent read-only
safety audit before the GP-4 live runs.

The loader uses volatile PS RAM and checks `BOOT_MODE & 0xF == 0` before
starting either image. Each run requests `SYST:TEARDOWN` and verifies both
parked cores, `L2=0`, and `TXGO=0`. Keep JTAG and Ethernet connected through
verification. A failed teardown ends the run and prevents further regression
cycles. Consult the archive for the last observed board state.

## Offline verification

```powershell
python tools/hw/test_hw_tools.py
python -m py_compile tools/hw/regress.py tools/hw/soak.py tools/hw/test_hw_tools.py
python tools/hw/regress.py --help
python tools/hw/soak.py --help
```

## Live runs after the audit

```powershell
python tools/hw/regress.py --repeats 3
python tools/hw/soak.py --duration-sec 180 --interval-sec 30 --drills
```

Both use the image set and SHA-256 manifest under `zynq/build/amp/`. Use
`regress.py --build` to rebuild before a regression. If the worktree lacks the
default LVGL 9.3 checkout, supply `--lvgl-source-dir` to the regression build
or `-LvglSourceDir` to `zynq/scripts/build_amp.ps1`. Both live entry points
accept `--host` for the board's IPv4 address. The default is `192.168.2.1`.

The soak defaults to one hour with 600-second snapshots. `--preset` accepts
`1h`, `8h`, and `24h`. `--duration-sec` overrides the preset. Before the
steady sampling interval starts, `--warmup-sec` (default 5) waits for 180
active WS frames so the CPU0 FPS baseline reflects streaming. An unrecoverable
disconnect or a frame timeout fails warmup. Set
`--warmup-sec 0` to skip the warmup, including in offline tests. Startup,
warmup, optional drills, and teardown are outside the requested sampling
duration. Runs over 3600 seconds require explicit user permission and
`--allow-unattended-over-1h`.

## Measurements and archives

- Regression archives each complete suite result, command logs, the verified
  image hashes, the manifest, `summary.json`, and `report.md` under
  `zynq/build/regress/<YYYYMMDD-HHMMSS>/`. Repeat consistency requires all
  cycles to pass with equal packet and frame counts, gzip size, link rate, TCP
  bytes, and sequence-gap and Ethernet drop counters. Sequence gaps and
  Ethernet drops must be zero. Concurrent-stress WS backpressure drops may
  vary by up to `max(5, 25% of the maximum)` and may not exceed 64. The allowed
  performance spread is 5% for UI and WS FPS and 10% for TCP throughput,
  calculated as range divided by maximum. The report includes stress drops.
- Soak writes `timeline.json` after each snapshot and a final `report.md` under
  `zynq/build/regress/soak-<YYYYMMDD-HHMMSS>/`. UI FPS is the CPU0 render rate.
  Each snapshot records `baseline_ws_clients` and `baseline_fps`. The first FPS
  sample at each WebSocket client count sets the drift baseline for that count.
  If snapshots show multiple client counts, the timeline and report include an
  informational note.
  WS FPS is calculated from verified waveform frames received over each
  sampling interval. Sequence gaps are counted within a WS connection.
  The first interval uses Snapshot 0 as the starting point for both metrics.
  The firmware's global WS drop counter covers server-side backpressure.
- The sampler stops on absolute UI FPS drift greater than 5% at a given client
  count, hardware, allocation, or pool errors, more than eight WebSocket clients,
  three failed connection attempts, or four strictly rising `mem_max` samples.
  The last condition flags a suspected leak based
  on the lwIP high-water mark. The firmware does not expose current heap
  usage. The incident directory preserves the trigger timeline and read-back
  bytes for both OCM regions, plus any read-back errors.
- The four drills run before the FPS baseline to keep intentional workload
  changes out of the steady-state comparison. They exercise overlapping
  HTTP refresh and WS clients, one slow WS reader, abrupt TCP and WS socket
  resets followed by recovery, and three SCPI rounds alternating 64 Kpts
  and 10 Mpts. The bank-switch metric is a lower bound proven by changed,
  completed depths in the drill. The firmware does not publish an active
  bank index or cumulative commit counter. `ACQ:MDEPTH?` supplies the active
  depth, sample rate, and busy flag at each snapshot.

The Markdown tables are formatted for `zynq/TASKS.md`. The output tree is
gitignored.
