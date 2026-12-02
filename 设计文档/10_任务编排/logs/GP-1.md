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
