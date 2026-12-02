# FreeScope GP-2 PL baseline

## Architecture

- **Receive.** The frame-word interface accepts eight LVDS bytes on a valid/ready handshake. An adjacent-frame window applies per-lane bitslip and configurable inversion. Sync training requires eight consecutive matching frames across all lanes. The stream packs chronological samples into contiguous, channel-major byte groups, with two samples per channel in Quad, four in Dual, and eight in Single. The receiver has one frame of history and requires a subsequent accepted frame to emit its final word. After training, allow one frame to prime the data path. The provisional lane map follows the DSP model.
- **Trigger and histogram.** The top serializes the selected channel's samples in order. DC edge and pulse-width detection use the DSP model's arm and Schmitt thresholds. Width supports positive, negative, or either polarity and strict less-than, strict greater-than, or equality in sample clocks. Holdoff suppresses subsequent events for the programmed number of accepted samples. The event appears 16 clocks after detection with a Q16 sample position modulo 65536. Four 256-bin histogram banks accept offset-binary codes and expose saturating `uint32_t` counts. A forwarding pipeline covers consecutive and interleaved writes to the same bin. Pause input and drain the sample and count pipelines for a coherent software readout.
- **Deep DMA.** The 64-bit write master issues one 16-beat incrementing burst at a time with independent AW and W handshakes. The committed pointer advances on an OKAY write response. The IRQ pulses at the watermark crossing, bank rollover, or a write error. The default ring alternates between MEM-001 bank A at `0x12000000` and bank B at `0x18000000`, each 96 MiB. The DMA stores packed ADC bytes. The CPU's existing channel-plane Q8.8 layout and min/max pyramids require a conversion step. A producer must supply complete bursts.
- **Phosphor.** Four default 512 x 256 x 4-bit planes hold eight vertical pixels per 32-bit block RAM word. The span rasterizer builds masks from adjacent selected-channel samples. An external producer can supply the same masks when the internal rasterizer is disabled. Hits increment each selected nibble by two with saturation at 15. A decay scan starts every 4,166,667 clocks at 250 MHz, subtracts one from nonzero heat, and streams pixels with valid/ready flow control. The heat nibble expands to a six-bit index by bit replication. The RGB565 ROM equals the C4 renderer at intensity 100 for all 256 channel/heat combinations. The output supplies a channel-major word address and the pixel index within that vertical group.

The top level uses one evaluation clock. Acquisition sample processing advances at up to one selected-channel sample per clock, with further backpressure from the span rasterizer and decay scan. The OOC design uses the logical frame interface. The separate Xilinx lane cell provides IBUFDS, IDELAYE2, and ISERDESE2 ports for a future board wrapper.

## AXI-Lite register map

| Byte offset | Access | Value |
|---|---|---|
| `0x0000` | R | Magic `0x4653504C` (FSPL) |
| `0x0004` | R | Version `0x00010000` (major 1, minor 0) |
| `0x0008` | R | Features, bits 0 through 4 for RX, TRIG, DMA, DPO, HIST |
| `0x000C` | R/W | Bank A base |
| `0x0010` | R/W | Size of each bank in bytes |
| `0x0014` | R | Committed write offset in the current bank |
| `0x0018` | R | Current write bank, 0 for A and 1 for B |
| `0x001C` | R | Histogram ready in bit 0 |
| `0x1000 + 0x400*ch + 4*bin` | R | Channel `ch`, voltage-code bin `bin` |

Both writable registers require an idle DMA, a full word strobe, and burst alignment. Reconfiguration restarts the ring at bank A. CPU0 owns the DDR reservation and must coordinate bank ownership and cache maintenance before consuming a completed range. The C11 probe requires a safely readable MMIO aperture and selects NEON for a null aperture, different magic, unsupported major version, or missing requested feature bits. Its caller supplies null when the active hardware map has no endpoint.

## Simulation and synthesis

Run from the repository root in PowerShell.

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File zynq/pl/scripts/run_sim.ps1
$tcl = (Resolve-Path 'zynq/pl/scripts/synth_ooc.tcl').Path
New-Item -ItemType Directory -Force 'zynq/pl/build' | Out-Null
Push-Location 'zynq/pl/build'
try {
    & 'G:\dowmload\Vivado20222\Vivado\2022.2\bin\vivado.bat' -mode batch -source $tcl -nojournal -log vivado_ooc_final.log
} finally {
    Pop-Location
}
```

The simulation script builds the host vector generator with the repository ADC and trigger sources. It extracts the C4 renderer's LUT method, RGB565 packer, and theme palette into an ignored build header. It runs `xvlog`, `xelab`, and `xsim` and requires both the PASS marker and a simulator log free of fatal errors. The testbench covers 96 skewed ADC data frames across all three modes, 1,500 trigger samples, randomized DMA stalls, the DMA watermark, bank rollover and error response, histogram forwarding, and all LUT entries. The top-level test exercises the raster-enabled ADC path and reads the histogram through AXI-Lite. MinGW64 C11 host tests passed and ARM GCC compiled the probe and test translation units for Cortex-A9 with `-Werror`.

### Measured OOC results

Vivado 2022.2, `xc7z020clg400-2`, default four 512 x 256 planes, 4.000 ns clock. Reports are in the ignored `build/` directory.

| Metric | Actual | Budget or target |
|---|---:|---:|
| Slice LUTs | 3,284 | 53,200 |
| Slice registers (FF) | 1,667 | 106,400 device total |
| RAMB36E1 | 64 | |
| RAMB18E1 | 4 | |
| BRAM36 equivalents | 66 | 68 |
| DSP48E1 | 0 | 0 in the accelerator estimate |
| WNS | -3.412 ns | >= 0 ns |
| TNS | -2,404.940 ns | 0 ns |

The resource ceilings are met. The 250 MHz setup target remains open with 1,345 failing endpoints. The worst path is in histogram forwarding and count arithmetic. These results come from synthesis with only a logical clock constraint. Vivado flagged the absence of a board clock-buffer location for delay and skew estimation.

## What is still missing before board bring-up

- Approved schematic and pinout for all data pairs, LCLK, and FCLK. The physical pin constraints are TBD.
- Verified clock tree, divider and reset sequence, IDELAYCTRL reference clock, ADC-to-PL clock crossing, and buffering sized for an ADC that cannot accept backpressure.
- Confirmed I/O bank voltages, I/O standards, differential termination, and PCB lane-to-clock length matching.
- HMCAD1511 datasheet verification of serial order and frame phase, the three lane maps, sync and ramp training patterns, and the SPI configuration sequence.
- Full-rate multi-sample processing and acquisition buffering for the specified ADC rates. The stitched baseline serializes one channel at a time.
- Timing closure, PS AXI HP integration, DMA bank ownership, and a framebuffer writer and UI clipping policy for the RGB565 stream. The probe is a standalone stub.
