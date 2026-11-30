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

## C2 实验优先级及 C3 测量计划

C2 从通过 CRC 的 C1 基线出发。每次改一个变量，沿用两次、十场景、每场景 12 帧的测法，记录渲染和 flush 的 GTC tick、headless framebuffer FPS 及各场景 CRC32。以下收益为待测假设。结合两次 C1 中场景 framebuffer 均值最大相对差 2.50843%，接近该幅度的变化需增加重复次数后再判断。

| 优先级 | 实验 | 预期收益 | 测量方法 | 成本与风险 |
|---|---|---|---|---|
| C2-1 | 1:1 平坦 MMU section table，DDR 映射为 Normal WB-WA，依次启用 L1 与 L2 | 减少逐次 DDR 等待，提高填充和 blit 的有效速率。对全屏、多次覆盖和小块重用分别观察 | 保持 XRGB8888 和整帧 clean，比较 MMU off、WB-WA+L1、WB-WA+L1/L2。核验各版本的页表属性、SCTLR 和 L2 状态，比较 `full_screen_fill` 的有效 MB/s、各场景渲染与 flush 周期，验证 10/10 CRC | 高。页表和域权限错误可导致 Abort。把外设区设为 Device，保留 OCM 结果区的可回读性，检查 TLB 同步、缓存维护和 L2 写回可见性 |
| C2-2 | XRGB8888 对比 RGB565 | 单帧 payload 从 9,331,200 B 降到 4,665,600 B。顺序写入场景可减少传输，整体速度受像素转换和缓存状态影响 | 固定 C2-1 选定的缓存配置，比较整屏填充、blit、文本及 alpha 的周期、FPS 和有效 MB/s，两种格式分别使用相应的 CRC 参考 | 低。两次构建，检查格式、stride 和色彩量化 |
| C2-3 | Dirty rectangle cache clean 对比整帧 clean | `partial_refresh` 的稳态帧最多覆盖约 14,112 条 line（按 12 个 160×56 区域逐行、每行最多 21 条计），低于整帧 291,600 条。优先减少遍历和写回 | 保留首帧整屏 clean，分别记录首帧和后 11 帧的 dirty 行数、flush 周期及 framebuffer 周期。额外用停机回读验证写回可见性和 CRC | 中。覆盖旧位置和新位置，按 32 B 对齐，去重重叠区间，并保留末尾 DSB |
| C2-4 | `-O2`、`-O3`、`-Os` | 循环展开和内联可能降低热点周期，较小代码体积可能改善 I-cache 局部性 | 固定 MMU、像素格式和 clean 方案，逐档比较 ELF `.text` 大小、场景渲染周期和 CRC，重点看 `text`、`scope`、`animated_multi_widget` | 低。三次构建，留意指令体积和场景间回退 |
| C2-5 | NEON fill、blit、逐像素 alpha | 以向量存储和运算降低每像素指令开销。收益取决于 DDR 等待和对齐 | 在相同 framebuffer 上逐个启用内核。比较标量和 NEON 的 fill、blit 及独立逐像素 alpha 小基准，检查尾部、对齐、舍入和逐格式 CRC | 中高。需要标量尾部和相同的混合舍入，带宽受限时收益可能较小 |
| C3 | LVGL 真实 widget/scope 和 FreeRTOS 开销 | 取得真实 invalidation、重绘、flush 和调度成本，为界面帧预算提供数据 | 在同一分辨率、像素格式、输入序列和缓存配置下，先做裸机 LVGL widget/scope，与合成 scene engine 对比更新时间、绘制/flush 时间、dirty 像素数、内存峰值、P95 和 CRC。再在同一 LVGL 场景上对比裸机与 FreeRTOS 单渲染任务，测 tick ISR、任务切换和唤醒延迟。最后加入有固定频率和负载的模拟采集任务，测 P95 抖动 | 高。固定输入和时间基准，先验证各后端的图像正确性，再比较时间。让 RTOS 和 UI 工作负载各有单独对照 |
