# Zynq-7020 port

Build LVGL 9.3 with `LV_CONF_PATH` pointing at `lv_conf_baremetal.h` and
compile the core, waveform and UI sources with the configure-generated
`font_data.cpp`. Use `src/platform_zynq_template.cpp.tpl` as the starting
point for the board adapter. A board entry point replaces `main.cpp` and
the desktop files `platform_pc.cpp` and `platform_cli.cpp`.

## Platform functions

- `createDisplay(w, h)` creates the LVGL display at the panel resolution.
  Set `ui::scale.factor` before `ui::initFonts()` and `ScopeView::build()`.
  The template uses 2160 x 1080 at scale 1.0 with a little-endian ARGB8888
  scanout framebuffer. Confirm byte order, hardware pitch and alpha handling.
- The flush callback copies each dirty rectangle with the LVGL source
  stride and the display controller's destination stride. Clean every
  written cache range before DMA reads it, or map the framebuffer according
  to the board's coherency policy. For asynchronous copies, call
  `lv_display_flush_ready()` only after the transfer has completed. A
  single scanout buffer can tear. Add vblank synchronization or page
  flipping if the display requires it.
- `attachInput()` registers touch and encoder readers. Report calibrated
  device pixels and touch state, and keep the last coordinates on release.
  Return debounced signed detents. The main loop consumes them with
  `takeEncoderSteps()` and calls `view.knobTurn(steps)` once. Keep LVGL and
  model calls in the main loop. IRQ handlers should only collect input.
- `ticksMs()` returns wraparound monotonic milliseconds to LVGL.
  `monotonicSeconds()` drives `model.advance()` and `sleepMs()` yields
  between iterations. For the status clock, provide libc wall time via the
  BSP RTC if the integrated core uses `std::time` and `std::localtime`.
- `readStorage()` and `writeStorage()` transfer one opaque settings block.
  On QSPI, reserve independent erase sectors and define how a complete
  write is selected after power loss. Use the model's versioned settings
  API to produce and validate the block. The desktop adapter exposes the
  same hook, using `freescope-settings.bin` in the working directory.
- `screenshot()` can export the framebuffer through a board debug channel.
  The template returns `false` until a board transport is supplied.

## DDR budget at scale 1.0

| Allocation | Calculation | Bytes |
|---|---|---:|
| LVGL TLSF pool | 4 MiB fixed, including font objects and glyph caches | 4,194,304 |
| Two partial LVGL draw buffers | 2 x 2160 x 32 x 4 | 552,960 |
| One scanout framebuffer | 2160 x 1080 x 4 | 9,331,200 |
| Shared waveform pixel storage | 2160 x 900 x 4 | 7,776,000 |
| Sum | Excludes the core, application stack, C++ overhead and BSP | 21,854,464 |

The waveform allocation covers all disjoint diagram panes together. A
second scanout framebuffer adds 9,331,200 bytes before pitch padding.
The two embedded TTF faces occupy 211,336 bytes of read-only image data.
LVGL's built-in font tables also occupy read-only image data.

Place the framebuffer, draw buffers, LVGL pool and application heap in
DDR, with framebuffer alignment as required by the DMA engine. The current
view allocates waveform storage once through a C++ vector. Provide at least
8 MiB of C++ heap initially, separate from the LVGL pool, or adapt the view
to use a linker-placed buffer. Run static constructors and initialize
`.data` and `.bss` before using LVGL. Put `ScopeModel` and `ScopeView` in
static storage on the target. Start with a 64 KiB main stack, budget IRQ
stacks separately and measure stack high-water marks on the actual build.
Check the link map for DDR overlap, font placement and boot image size.

Build for Cortex-A9 and match the BSP floating-point ABI across every
object and library. `-mcpu=cortex-a9 -mfpu=neon` enables the relevant target
instruction set when supported by the toolchain. Enable VFP/NEON in startup
code before executing it. The rasterizer currently uses scalar double
arithmetic. NEON can accelerate integer/float buffer work on Cortex-A9.
Profile acquisition, alpha blending and DDR traffic before changing the
sampling precision or implementing intrinsics.

## First image

1. Bring up clocks, DDR, UART and the panel/controller using the BSP.
2. Show a static color-bar buffer. Verify pitch, channel order, orientation
   and the cache-maintenance path with a small CPU-written test rectangle.
3. Start LVGL with the bare-metal configuration and display a solid
   rectangle using the flush callback. Confirm continued refresh with the
   hardware tick and validate the readout of the fixed LVGL pool.
4. Link the generated font data and build the view at scale 1.0. Check
   trace images, text and overlay geometry first with simulated input.
5. Calibrate touch, enable the physical encoder and validate drag, drop,
   menu and Run/Stop. Exercise settings storage and measure frame time,
   stack high water and sustained DDR/scanout behavior.

Real hardware verification is pending for ARM compilation and linkage,
the deployed DDR map and stack sizes, scanout format/timing and tearing,
cache/DMA coherency, RTC, touch calibration, encoder interrupts, QSPI
power-loss recovery, and throughput with acquisition active.
