# Freescope simulator architecture (iteration 2)

Goal: one code base that runs as a crisp desktop simulator and moves to Zynq-7020 bare metal (Cortex-A9, no OS) without rewrites. The desktop adds an SDL port. The target adds a framebuffer/touch/encoder port.

## 1. Layers

```
 platform (PC: SDL window, mouse, wheel, files)     platform (Zynq: framebuffer, touch, encoder, flash)  <- only these differ
        |                                                   |
        +---------------- ui (LVGL views, src/view_*.cpp, ui_*.cpp) ----------------+
                                         |
                      render (waveform rasteriser, no LVGL types)
                                         |
                 core (scope_model, dialog, format, fixed.hpp, FFT, measure)
```

| Layer | Files | Rules |
|---|---|---|
| core | `scope_model.*`, `scope_dialog.cpp`, `scope_format.*`, `scope_ui_state.hpp`, `fixed.hpp`, `core_*.cpp` | No LVGL/SDL, no iostream, no exceptions, no RTTI, no `new`/`std::string`/`std::vector` in steady state. Fixed-capacity types from `fixed.hpp`. Deterministic. Unit-testable on the host. |
| render | `waveform_*.cpp/hpp` | Pure C++ over caller-provided buffers. Converts sample columns to pixels. No LVGL types, no allocation. |
| ui | `scope_view.*`, `view_*.cpp`, `ui_*.cpp/hpp` | Reads core state structs, reports intent through `ScopeModel::dispatch`. No instrument logic. Draws in design units (see 3). |
| platform | `main.cpp`, `platform_*.cpp/hpp` | Window/display/input/time/storage. The only layer that includes SDL or Win32 headers. |

## 2. Budgets and measurements

| Item | Target |
|---|---|
| Idle frame (nothing changed) | 0 LVGL draw tasks. Only the waveform surface may redraw while acquiring. |
| Waveform draw | at most 8 draw tasks per diagram (blit of a pre-rasterised buffer), not one `lv_draw_line` per segment |
| Heap allocations per steady-state frame | 0 in core and render; ui state caches rebuilt only when `ScopeModel::revision()` changes |
| Static RAM of core | report with `sizeof` in the tests; `ScopeModel` below 64 KiB |
| LVGL pool | fixed `LV_MEM_SIZE`, report peak with `lv_mem_monitor` in `--bench` |
| PC frame time (software renderer, 2160 x 1080) | `--bench` prints avg/p95/max ms for 300 frames. Record before/after in `docs/PERF.md`. |

## 3. Resolution independence (fixes the blurry native window)

The UI is authored in a 2160 x 1080 **design space**. At run time a `UiScale` (double) maps design units to device pixels. The LVGL display is created at `round(2160*s) x round(1080*s)` so the SDL window is shown 1:1 with no texture scaling. The PC picks `s` from the monitor work area, rounded down to a multiple of 1/16 so strokes stay on the pixel grid. The target uses `s = 1`.

Rules:
- Every drawing primitive (`ui::fillRect`, `drawLine`, `drawText`, icons, hit regions) takes design units and converts once through `ui::px(v)`. Stroke widths use `max(1, round(w*s))`.
- Pointer coordinates are converted back with `ui::unpx()` before hit testing.
- Fonts are created at `round(base*s)` pixels. `ui::font()` returns the matching size.
- `--scale <0.4..1.0>` overrides, `--capture` defaults to 1.0 so screenshots stay 2160 x 1080.
- No `SDL_RenderSetLogicalSize` or window zoom is used any more.

## 4. Memory and state rules for core

- `scope_ui_state.hpp` uses `FixedString<N>` / `StaticVector<T,N>`. Getters return const references into model-owned storage or fill caller buffers. No per-call `std::string`.
- `ScopeModel::revision()` increments on every user-visible state change except live waveform animation and the clock. `ScopeModel::waveformRevision()` increments when a new captured frame is produced. The view re-reads and redraws chrome only when `revision()` changes, or once per second for the clock.
- Sample storage is preallocated static arrays (sizes constants in `scope_limits.hpp`).
- Persisted settings: `size_t ScopeModel::saveSettings(uint8_t* buffer, size_t capacity) const` and `bool loadSettings(const uint8_t*, size_t)`. Versioned, CRC-checked, no file I/O in core. The platform layer stores the bytes (file on PC, QSPI flash on target).

## 5. Bare-metal readiness checks (no ARM toolchain is installed here)

- Host build flags for core and render: `-fno-exceptions -fno-rtti -Wall -Wextra -Wpedantic -Wconversion -Wdouble-promotion -Wshadow`.
- Allocation test: tests replace global `operator new` with a counter and assert zero allocations for N frames of `advance()` + all state getters + the waveform rasteriser.
- Run the unit tests under `-fsanitize=address,undefined` when the toolchain supports it.
- `lv_conf_baremetal.h` documents the target configuration (builtin allocator, no OS, no SDL, fonts embedded). `tools/check_core_purity.py` fails if core/render include banned headers or call banned functions.
- `docs/ZYNQ_PORTING.md` lists everything the target port must provide (display flush, touch, encoder, tick, storage, fonts, linker/heap sizes, NEON notes) and how to compile the first image.

## 6. Ownership during this iteration

| Owner | Files |
|---|---|
| Codex job A (render/scale/perf/platform) | `ui_*`, `scope_view.*`, `view_*.cpp`, `main.cpp`, `waveform_*`, `platform_*`, `lv_conf*.h`, `CMakeLists.txt`, `tools/`, `docs/PERF.md`, `docs/ZYNQ_PORTING.md` |
| Codex job B (core/features) | `scope_model.*`, `scope_dialog.cpp`, `scope_format.*`, `scope_ui_state.hpp`, `core_*.cpp`, `scope_limits.hpp`, `tests/`, `docs/LOGIC_NOTES.md` |
| Claude | art direction and review, `DESIGN.md`, `docs/ARCHITECTURE.md`, requirement docs under `设计文档/`, final integration of new features in the view |

Job A must keep compiling against the current core API until job B lands. Job B must keep `fixed.hpp` API stable. After both finish, the view is switched to the new state structs in one integration pass.
