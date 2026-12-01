# 优化记录

## 2026-11-30 C1-5 实板分析

Zynq-7020 CPU0 单核运行，`-O2`、XRGB8888、2160×1080。两次各运行 10 个场景、每场景 12 帧，CRC 各 10/10 PASS。计时器为 GTC，固件按 333,333,343 Hz 换算时间。CPU 时钟约为 GTC 的两倍。原始数据和工具版本见 [BENCHMARK.md](BENCHMARK.md)。

| 120 帧汇总 | Run 1 | Run 2 |
|---|---:|---:|
| 渲染总 GTC tick | 7,679,896,410 | 7,862,317,444 |
| flush 总 GTC tick | 262,449,413 | 262,449,149 |
| 渲染均值（GTC tick/帧） | 63,999,136.75 | 65,519,312.03 |
| flush 均值（GTC tick/帧） | 2,187,078.44 | 2,187,076.24 |
| 渲染均值（ms/帧） | 191.997 | 196.558 |
| flush 均值（ms/帧） | 6.561 | 6.561 |
| headless framebuffer 均值（ms/帧） | 198.559 | 203.119 |
| flush 占计时比例 | 3.304% | 3.230% |

### 瓶颈排序

1. **不经数据缓存的 DDR framebuffer 写入。** MMU 关闭，DDR 数据按 Strongly-Ordered 属性访问。虽然 OpenOCD 显示 CPU0 的 SCTLR D-cache 控制位为 1，DDR 数据不经 D-cache，L2 控制寄存器也为 0。只做整帧填充的 `full_screen_fill` 花费 52.497 / 53.855 M GTC tick，约 157.490 / 161.564 ms。按 9,331,200 B 除以渲染时间，得到 59.25 / 57.76 MB/s 的有效写入速率。若计入 flush，则为 56.88 / 55.50 MB/s。这里的 MB/s 用十进制，包含代码和存储等待的影响。DDR 控制器总流量和带宽峰值需要单独测量。
2. **场景绘制与额外像素写入。** `text` 为 100.477 / 101.919 M GTC tick/帧，`animated_multi_widget` 为 91.673 / 93.935 M，`rectangles` 为 85.384 / 87.581 M，`alpha_blend` 为 83.389 / 85.525 M。它们每帧先整屏清底，再执行细碎绘制或覆盖写入。`text` 的字形位图扫描和小矩形调用值得单独计时。当前 `alpha_blend` 对每个矩形计算一次混合色，随后填充，不能从该场景时间单独得出逐像素混合开销。
3. **固定整帧 cache clean 开销。** 每帧执行 291,600 次 32 B cache line clean 和末尾的 DSB，即使 DDR 不经 D-cache 也需遍历。两次整组均约 2.187 M GTC tick/帧。它占总计时约 3.2%–3.3%，但在 `partial_refresh` 场景中分别占 24.22% 和 23.76%。该场景首帧还包含整屏初始化，后 11 帧只更新局部。启用 WB-WA 后，cache clean 的耗时和实际写回流量需要重测。

## C2b 实板分析

每组使用两次各 120 帧的硬件数据。逐场景 CRC、GTC 原始周期、加速比、复跑差、ELF 大小与哈希见 [实板基准](BENCHMARK.md#c2-实验对照与状态)。

| 对照 | 实测变化 |
|---|---|
| C1 → MMU-L1 | headless framebuffer 从 200.839 降至 28.717 ms/帧，整屏填充的有效写入从 58.493 升至 533.347 MB/s。 |
| MMU-L1 → MMU-L1-L2 | 渲染从 22.149 降至 13.196 ms/帧，flush 从 6.567 升至 12.714 ms/帧。逐条调用 PL310 clean 增加了 flush 耗时，渲染收益仍使总时间下降 9.78%，因此后续实验采用 MMU-L1-L2。 |
| XRGB8888 → RGB565，整帧清理 | 单帧从 9,331,200 B 减至 4,665,600 B，flush 从 12.714 降至 6.796 ms/帧，总时间下降 22.21%。渲染从 13.196 升至 13.360 ms/帧。 |
| 整帧 → dirty flush | `partial_refresh` 的 flush 在 XRGB8888 从 12.493 降至 2.764 ms/帧，下降 77.88%。RGB565 从 6.361 降至 1.662 ms/帧，下降 73.87%。这些均值含首帧全屏清理，其他九个场景仍使用全帧清理。 |
| XRGB8888 `-O2` → `-O3` / `-Os` | 保持 dirty flush，`-O3` 总时间下降 15.36%，`.text` 从 14,444 B 增至 19,728 B。`-Os` 将 `.text` 缩至 13,096 B，总时间上升 30.71%。两组 NEON 采用 XRGB8888 对照中最快的 `-O3`。 |
| XRGB8888 `-O3` 标量 → NEON | 渲染从 9.375 降至 8.649 ms/帧，下降 7.74%。flush 基本持平，仍占总时间的 57.59%，所以总时间下降 3.41% 至 20.391 ms/帧。 |
| RGB565 `-O2` 标量 → `-O3` + NEON | 总时间从 19.687 降至 11.601 ms/帧。两个因素同时变化，单独的 RGB565 NEON 收益尚未测量。 |

## C3 裸机与 FreeRTOS 架构结论

六组 C3 测量均在 2160 × 1080 上使用相同的 LVGL 9.3 scene、双 2160 × 64 draw buffer 和确定性 36 帧输入。每组两次连续实板运行均为 3/3 阶段 CRC PASS、AHB-AP DDR 像素匹配和 Breakpoint 2 teardown PASS。阶段耗时、调度指标、内存、复跑差和 ELF 哈希见 [C3 实板数据](BENCHMARK.md#c3-lvgl-实板结果)。

FreeRTOS 单任务相对同格式裸机的 active phase 总帧均值如下。增量和百分比按两次运行统计均值求得。

| 像素格式 | 阶段 | 裸机 µs | FreeRTOS 单任务 µs | 增量 µs | 帧时间增量 | headless FPS 变化 |
|---|---|---:|---:|---:|---:|---:|
| XRGB8888 | live_waveform | 46,458 | 46,641.5 | 183.5 | +0.395% | −0.390% |
| XRGB8888 | menu_interact | 57,930 | 58,147.5 | 217.5 | +0.375% | −0.371% |
| RGB565 | live_waveform | 42,568.5 | 42,684.5 | 116 | +0.273% | −0.272% |
| RGB565 | menu_interact | 50,892.5 | 51,037.5 | 145 | +0.285% | −0.285% |

裸机到 FreeRTOS 单渲染任务帧时间增量为约 0.27% 至 0.40%，headless DDR FPS 下降 0.27% 至 0.39%。裸机适用于应用简单且单帧延迟为优先目标的执行路径。FreeRTOS 在本场景的帧调度税低于 0.4%，同时提供渲染任务、通知和背景工作的独立调度。

将 1 kHz 高优先级模拟采集/DSP 任务放在同一 Cortex-A9 核心上运行，与 FreeRTOS 单任务对比如下。该任务对 2048 个确定性样本执行 trigger search 和 envelope 工作。

| 像素格式 | 阶段 | FreeRTOS 单任务 µs | FreeRTOS + 采集 µs | 增量 µs | 帧时间增量 | headless FPS 变化 |
|---|---|---:|---:|---:|---:|---:|
| XRGB8888 | live_waveform | 46,641.5 | 49,070 | 2,428.5 | +5.207% | −4.949% |
| XRGB8888 | menu_interact | 58,147.5 | 61,232.5 | 3,085 | +5.305% | −5.041% |
| RGB565 | live_waveform | 42,684.5 | 44,905 | 2,220.5 | +5.202% | −4.945% |
| RGB565 | menu_interact | 51,037.5 | 53,712 | 2,674.5 | +5.240% | −4.979% |

同核采集任务将 live 帧耗时增加约 5.20% 至 5.21%，headless DDR FPS 下降约 4.95%。menu 帧耗时增加约 5.24% 至 5.31%，headless DDR FPS 下降 4.98% 至 5.04%。两次运行中每次完成 36 次任务通知，平均通知延迟为 302.334 至 367.266 µs，最大为 884.088 至 944.019 µs。FreeRTOS 单任务 tick ISR 平均耗时为 0.906 至 0.939 µs，加采集任务后为 1.170 至 1.233 µs。

高优先级背景任务与 UI 任务隔离可以用于产品采集/DSP 的调度边界，但本次同核模拟增加了约 5.2% 的 UI 帧时间。C3 没有在第二个 Cortex-A9 核心上运行 acquisition 任务，也没有测量 PL 数据采集，因而没有双核卸载的实测比较值。

本次所有 live 和 menu active 帧均有 0% 达到 16.67 ms 的 60 FPS 预算和 33.33 ms 的 30 FPS 预算。Idle 阶段 11 帧确认零 flush，唯一的时钟更新帧在两项预算内。这些 FPS 是 headless DDR 测量，不是实际面板扫描数据。

像素输出缓冲占用为 XRGB8888 framebuffer 9,331,200 B、RGB565 4,665,600 B；两个 partial draw buffer 合计为 1,105,920 B 和 552,960 B。RGB565 的测量在各调度模式和所有阶段中都具有更短总帧耗时，并减少一半 framebuffer 和 draw buffer DDR 容量。建议将 RGB565 作为本项目的优先评估格式，LT9211C 输出前保留格式适配和 dirty update，并对实际显示时序与扫描独立测量。

# C4 waveform path

C4c compiles the ARM workload with `FREESCOPE_CACHE_MODE=2` and both references with floating-point contraction disabled. LVGL uses integer glyph advances and baseline offsets from the baked Barlow faces. The live path scans active pane columns, records vertical spans once per column and submits one batched cache clean per frame. The first 11 idle frames reuse the previous image. The last frame updates only the clock, while the FreeRTOS acquisition task finishes after 24 captures.

C4-2 measured 9.081 ms mean live frame time in both runs. C4-3 measured 4.397 and 4.392 ms. All three fast-path variants showed zero live LVGL flushes and background copies. C4-4 re-arms Auto acquisition after forced warm-up so its 24 timed captures reach the renderer. The lossless RLE readback moved 404,788 bytes in 5.125 s for the 4,665,600-byte framebuffer. [C4c timings and verification](BENCHMARK.md#c4c-real-scopemodel-workload-on-zynq-7020)
