# GP-1 Phase A — Serial bus decoding and search

- Date 2026-12-03. Worktree `G:\Freescope-wt\GP-1`, branch `GP-1/protocol-decode`, baseline `f9a3b8c`.
- Added freestanding UART, I²C, SPI, classic CAN and LIN decoders, stateful Schmitt slicing, caller-owned event output and a budgeted event search cursor.
- Event offsets are inclusive and relative to the capture. The result reports dropped events and aggregates errors even when the output span fills. CAN and LIN frame events summarize up to four payload bytes in bus order. Each byte also has its own data event. LIN response length comes from the caller's schedule. CAN arbitration-loss detection takes an optional synchronized transmitter trace.
- The Python encoder generates Q8.8 captures with finite edge slopes, deterministic jitter, noise and protocol fault injection. The verifier compares independently specified event fields, flags and baud estimates and checks sample bounds. Its temporary runner and vectors live under ignored `dsp/build/tmp/`.

| Command | Result |
| --- | --- |
| `python -I dsp/tools/check_dsp_purity.py --strict` | 0 violations across 36 source files |
| `powershell -ExecutionPolicy Bypass -File dsp/tools/verify.ps1 All` | Exit 0. Nine existing DSP and six protocol test groups passed with zero counted heap allocations. DSP benchmarks ran and all 16 Cortex-A9 objects compiled with `-Werror`. |
| `python -I dsp/tests/golden/verify_protocol_golden.py` | 38/38 captures passed, 125 matching events |

The top-level regression script's existing DSP entry point includes the new tests through `verify.ps1`. Independent cross-audit verdict: **PASS (0 Blocker / 0 High / 0 Medium / 0 Low)** — verified all 5 protocol decoders, independent Python encoder golden suite (38/38, 125 events), zero steady-state allocations, 36-file DSP purity (0 violations), and 16 ARM Cortex-A9 `-Werror` objects. Merged to `main`.

## GP-1 Phase B ? Serial Bus Decode & Search Integration

- Added UART, I2C, SPI, CAN and LIN to the shared model, with opt-in demo signals, a fixed 32-event buffer and four events per page. Settings v5 carries the bus configuration in the main setup and saved slots. The loader retains the v1?v4 paths and also accepts earlier v5 blobs.
- Added a Bus menu, waveform-aligned decode ribbon and paginated Bus Events table to PC, Zynq LVGL and AMP Web. The direct RGB565 renderer clips the ribbon and table. CPU0 publishes bus state and events in the existing UI seqlock snapshot. The AMP control server routes BUS SCPI commands from TCP and WebSocket to CPU0.
- Search freezes a live capture, scans at most 65,536 sample positions per tick, and centers the waveform on the next error, ID, address or value match. I2C and SPI retain decoder state across chunks. UART, CAN and LIN use overlapping windows, so timed frames that exceed the available window context may be missed. The table displays events decoded from the current screen window.
- The prescribed verify_all script reported **10 passed, 0 failed, 0 skipped**, including the Cortex-A9 AMP build with warnings as errors. Core and DSP purity reported zero violations. DSP protocol golden verification passed 38/38 captures and 125 matching events. The 10 Mpts model search tests counted zero heap allocations. Host coverage also included I2C and SPI chunk boundaries, v5 roundtrip and v4 loading, SCPI rejection cases, UI snapshot transport, and native table paging and RGB565 clipping.
- The PC simulator built successfully. The AMP build regenerated the embedded Web asset at 22,421 gzip bytes. The generated payload decompresses byte for byte to the source HTML, and the embedded JavaScript parses successfully.
- Hardware performance and steady-state allocation telemetry remain part of Wave 3.
- Independent Cross-Audit (2026-12-03):
  - **R1 findings (`0 Blocker / 1 High / 1 Medium / 1 Low`)**:
    - High: `zynq/c4/rgb565_waveform.cpp` `collectGlobalClips` could push up to 9 clip rects (Menu + Bus table + Bus ribbon + Toast + Notifications + Keyboard + Spectrum + Zoom + XY) into `lv_area_t[8]`. Fixed with `kMaxGlobalClips = 12`, array-reference signature, bounds-checked `push()`, and 9-overlay regression in `render_tests.cpp`.
    - Medium: `simulator/src/core_bus.cpp` `decodeBus()` / `recordTime()` / `indexAt()` lacked null-sample and positive finite `sampleRateHz`/`voltsPerCode` guards. Fixed and covered in `model_tests.cpp`.
    - Low: `zynq/amp/cpu0/bus_scpi.cpp` `BUS:EVENTS?` newline reserve on tight buffers and `span > 0.0` guards in `view_traces.cpp` / `ui_json.cpp`. Fixed and covered in `amp_bus_tests.cpp`.
  - **R2 Verdict**: **PASS (`0 Blocker / 0 High / 0 Medium / 0 Low`)** — independently re-verified `tools/verify_all.ps1` **10/10 PASS in 71.58 s** (Core/DSP purity 0 violations, 38/38 protocol golden, 163/163 IEEE/spectrum golden, `model_tests`, `render_tests`, `pc_host_tests`, `net_proto_tests`, `amp_ipc_tests`, ARM Cortex-A9 `-Werror` AMP build, 0 external CDN URLs). Merged to `main`.
