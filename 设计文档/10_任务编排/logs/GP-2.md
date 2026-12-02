# GP-2 execution log

## 2026-12-03

- Added the frame-word receiver and Xilinx lane primitive cell, DC edge and pulse-width trigger, MEM-001 burst DMA, four phosphor planes, vertical span rasterizer, four voltage histograms, and the AXI-Lite capability and histogram registers under `zynq/pl/`.
- Built and ran the C++ vector generator against the repository ADC and trigger implementations and the extracted C4 renderer LUT. Vivado 2022.2 `xvlog`, `xelab`, and `xsim` completed. `tb_pl_baseline` passed at 11,400 ns with zero assertion failures. The tests covered 96 ADC data frames, 1,500 trigger samples, 64 DMA data beats under stalls, histogram read-modify-write hazards, phosphor decay, all 256 RGB565 entries, and a top-level histogram CSR read.
- MinGW64 C11 host probe tests passed. ARM GCC compiled the probe and host test source with `-mcpu=cortex-a9 -marm -std=c11 -Wall -Wextra -Werror -pedantic`.
- The initial Vivado attempt stalled during optimization and was stopped. The final OOC batch run completed for `xc7z020clg400-2` and reported 3,284 LUTs, 1,667 FF, 64 RAMB36E1, 4 RAMB18E1, and 0 DSP48E1. The 66 BRAM36 equivalents and LUT count pass the 68-tile and 53,200-LUT ceilings. At 250 MHz, WNS was -3.412 ns and TNS was -2,404.940 ns across 1,345 failing endpoints. Timing closure remains open.
- Hardware activity for this task was zero. Pinout, board clocks, bank voltages, length matching, and ADC training verification are pending. Full-rate acquisition, HP integration, and framebuffer output integration are listed separately in the PL README.

Local run artifacts are ignored under `zynq/pl/build/`. [PL baseline README](../../../zynq/pl/README.md)

### Independent Cross-Audit (2026-12-03)

- **Verdict**: **PASS (`0 Blocker / 0 High / 1 Medium / 1 Low`)**
- **Reproduced**:
  - `zynq/pl/scripts/run_sim.ps1` (Vivado 2022.2 `xvlog` / `xelab` / `xsim`): `PASS tb_pl_baseline` at `11,400 ns`, 0 fatal/error.
  - `zynq/pl/sw_stub/pl_accel_probe_tests.c` (MinGW64 C11 `-Wall -Wextra -Werror`): `PASS`.
  - `zynq/pl/sw_stub/pl_accel_probe.c` (`arm-none-eabi-gcc -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard -std=c11 -Os -Wall -Wextra -Werror -ffreestanding`): `PASS`.
  - Verified `zynq/pl/build/ooc_utilization.rpt` (`3,284` LUTs, `1,667` FF, `64` RAMB36E1 + `4` RAMB18E1 = `66` BRAM36 eq ≤ `68` budget, `0` DSP48E1) and `ooc_timing.rpt` (`WNS -3.412 ns`, `TNS -2,404.940 ns`, `WHS +0.249 ns`, `WPWS +0.870 ns`).
  - Redline check: 0 CORE-locked files touched, 0 existing Vivado project/bitstream files touched, 0 pin LOC / `PACKAGE_PIN` / `IOSTANDARD` constraints in `zynq/pl/constraints/ooc_clocks.xdc`.
- **Non-blocking findings**:
  - **Medium** (tracked for pre-bitstream timing closure): 250 MHz OOC setup timing remains open (`WNS -3.412 ns` in `pl_hist_bank` forwarding/increment `pl_phosphor_hist.v:155-161` and `-3.372 ns` in `pl_trigger_core.v:38-40,85-87`); transparently documented in `zynq/pl/README.md`.
  - **Low**: `tb_pl_top` (`tb_pl_baseline.v:285`) leaves `adc_aligned` unconnected (`VRFC 10-3645` warning), and `pl_deep_dma.v:107-117` uses 12-bit case literals against 13-bit `s_axi_araddr` (zero-extended cleanly).
