# Simulator performance

## Baseline

Windows, MinGW Release, LVGL 9.3, SDL 2.30.12 offscreen software renderer,
2160 x 1080, 300 timed `lv_timer_handler()` calls per scenario. The clock
advances by 33 ms per call. Busy and menu additionally invalidate the full
display before each timed call.

| Scenario | Avg ms | P95 ms | Max ms | LVGL used B | LVGL peak B |
|---|---:|---:|---:|---:|---:|
| Busy | 125.681 | 128.667 | 138.461 | 62,464 | 65,464 |
| Menu (Vertical) | 137.441 | 144.093 | 168.100 | 84,944 | 87,632 |
| Idle (stopped) | 125.666 | 132.344 | 142.834 | 84,944 | 87,632 |

Baseline BMPs in `build-pc2/a0.bmp` and `build-pc2/a0-menu.bmp`.

## After

`SDL_VIDEODRIVER=offscreen`, `build-pc2/freescope_simulator.exe --bench 300`.
The benchmark times the handler, including rasterization, LVGL drawing and
presentation. It advances the model before calling the handler. Draw tasks
are LVGL task creation events. Invalidation counts are LVGL area requests
before rectangle merging and include forced refresh requests. A warm-up
per scenario is excluded. LVGL peak is the allocator's cumulative high
water mark. The minimal baseline measured timing and LVGL memory.

| Scenario | Baseline avg / P95 / max ms | After avg / P95 / max ms | Invalidations | Draw tasks | LVGL used / peak B | Working set B |
|---|---:|---:|---:|---:|---:|---:|
| Busy | 125.681 / 128.667 / 138.461 | 38.526 / 52.353 / 61.738 | 1,500 | 200,100 | 63,016 / 66,480 | 58,642,432 |
| Menu (Vertical) | 137.441 / 144.093 / 168.100 | 42.361 / 54.757 / 62.059 | 2,100 | 273,000 | 85,576 / 88,880 | 58,707,968 |
| Idle (stopped) | 125.666 / 132.344 / 142.834 | 1.073 / 0.001 / 37.736 | 10 | 500 | 85,576 / 88,880 | 58,707,968 |

- The busy frame is 3.26x faster. On the pre-migration core, the waveform
  image plus revision tracking brought busy frames to 55.488 ms over a
  10-frame sample using the original partial buffers. A single direct
  desktop draw buffer runs draw callbacks once per dirty rectangle. The
  earlier 32 KiB partial buffers repeated the callbacks for each strip.
- The waveform rasterizer samples each column at quarter-pixel intervals,
  reusing the common boundary sample between columns. It accumulates the
  minimum and maximum rows and blends the edge pixels into one ARGB8888
  image per diagram. At full
  scale all panes share one 7,776,000-byte preallocation. An event or
  repaint can reuse the images until a revision or pane geometry changes.
- During the 300-frame idle run, the 10 status-clock updates account for
  all requests and draw tasks. A five-frame run between clock ticks
  reported zero invalidations and draw tasks. The integrated core updates
  its general revision when the visible history index advances, so the
  acquiring benchmark records extra chrome invalidation requests.

## Visual verification

| Scale | BMP size | Device pixel clicks |
|---:|---:|---|
| 1.0 | 2160 x 1080 | Menu `2100,1030`, Horizontal `1970,370` |
| 0.75 | 1620 x 810 | Menu `1575,773`, Horizontal `1478,278` |
| 0.5 | 1080 x 540 | Menu `1050,515`, Horizontal `985,185` |

All six clicks selected their expected controls. An SDL smoke test also
dragged C1 from the signal bar onto C2's pane at all three scales and
confirmed the resulting channel mask. Before rasterization, the
scale 1.0 images matched the baseline outside the clock digits. At scale
1.0 the new traces keep the channel colors and two-pixel core with
subpixel coverage at the edges. Also captured `--page 2 --do toolbar:2`,
`--layout 2 --pixel-native`, and `--native`. The offscreen driver's native
fit produced 945 x 473. At 1.0 the embedded font capture matches the raster
build outside the status clock when using the same core.

## Review notes

- The default interactive scale and `--native` fit display 0's usable
  bounds, allowing 48 pixels horizontally and 96 vertically for window
  chrome and margins. The clamp may produce 0.4 at the lower limit.
  Capture and benchmark default to 1.0. `--scale` takes precedence over
  the window mode, and `--zoom` remains an alias.
- The desktop byte-store hook uses an opaque file in the working directory.
  The existing in-memory preset controls and CLI startup behavior are preserved.
- A1 through A6 were captured against a pre-migration core in an isolated
  build while Job B's shared core was changing. A7 rebuilt and recaptured
  with the shared core. Render tests, strict purity, the desktop storage
  smoke test and capture from an executable-only directory passed. The MinGW
  linker lacks `libasan` and `libubsan`. The render suite passed with
  undefined-behavior checks in trap mode. Host syntax checks cover the
  bare-metal template and selected LVGL software-renderer and font units.
- The pre-migration and latest integrated model suites pass. The integrated
  build retains switch-exhaustiveness warnings for `Math` and
  `ZoomTimebase` in Job B's `scope_dialog.cpp`.
- Changed `CMakeLists.txt`, `lv_conf.h`, `lv_conf_baremetal.h`, `README.md`,
  `docs/PERF.md` and `docs/ZYNQ_PORTING.md`.
- Changed `src/main.cpp`, `src/platform.hpp`, `src/platform_cli.cpp`,
  `src/platform_cli.hpp`, `src/platform_pc.cpp`, `src/platform_pc.hpp`,
  `src/platform_zynq_template.cpp.tpl` and `src/font_data.hpp`. CMake
  generates `font_data.cpp` in the build directory.
- Changed `src/scope_view.cpp`, `src/scope_view.hpp`, `src/ui_draw.cpp`,
  `src/ui_draw.hpp`, `src/ui_fonts.cpp`, `src/ui_icons.cpp`,
  `src/ui_theme.hpp`, `src/view_diagrams.cpp`, `src/view_dialog.cpp`,
  `src/view_interact.cpp`, `src/view_nav.cpp`, `src/view_signalbar.cpp`,
  `src/view_status.cpp`, `src/view_toolbar.cpp` and `src/view_traces.cpp`.
- Added `src/waveform_raster.cpp`, `src/waveform_raster.hpp`,
  `tests/render_tests.cpp` and `tools/check_core_purity.py`.
