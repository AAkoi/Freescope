# Zynq PS 与 PL 设计

**状态：PS 侧双核 AMP（CPU0 本机 UI + CPU1 千兆网口/Web 服务）已实板验收（2026-12-02）；PL 逻辑与实体屏接口按硬件进度待补**

## 1. 硬件基线与已核实约束

- **目标芯片与当前验证平台**：XC7Z020-2（双核 Cortex-A9 约 666.67 MHz，带 VFPv3/NEON；单颗 512 MiB DDR3，400 MHz / 16 bit；GTC 333,333,343 Hz）。
- **已核实的验证板硬件红线**：
  - **JTAG 易失性加载**：当前全部实板测试通过 FT2232H D2XX + OpenOCD，在 `BOOT_MODE 0xF800025C` 低四位为 `0` 时加载到 DDR 运行，并强制执行双断点 teardown（关闭 GIC/定时器/GEM0 DMA/MMU/L1/PL310 L2/SCU）。
  - **QSPI Flash 阻塞**：当前验证板载 W25Q256 的 `IO0/IO1` 与 `MIO2/MIO3` 反接，硬 QSPI 无法冷启动，严禁向 QSPI/SD/EEPROM/eFuse 执行写入或擦除。
  - **PS 千兆网口 PHY 约束**：GEM0（`0xE000B000`，IRQ #54）在 MDIO 地址 `1` 读回 PHY ID `0x001CC870`，驱动**仅允许使用标准 IEEE 802.3 Clause-22 寄存器 `0..15`**，严禁写厂商专有扩展页寄存器。
- **采集、显示与外设协同**：HMCAD1511（1 GSPS ADC）、LT9211C（LVDS→MIPI 显示桥）、STM32（前端/面板/外设配置）和 CH32H417WEU6（USB 3.0 桥）接口清单见 [软件接口清单](../02_软件接口/软件接口清单.md)。

## 2. PS 侧已实板验证的架构结论

截至 2026-12-01，PS 侧已完成图形缓存/优化（C1/C2b）、真实 LVGL + FreeRTOS A/B 对比（C3）、独立 DSP 算法链（`dsp/`）及千兆网口服务器基线（N1）的验证，确立以下技术路线：

### 2.1 PS 图形、缓存与操作系统路线：**FreeRTOS 10.x + LVGL 9.3 + RGB565 + MMU/L1/L2**

1. **缓存与像素格式基线（C1 → C2b，2160×1080 headless DDR framebuffer，全部 10/10 CRC32 PASS）**：
   - C1 基线（无 MMU/L2，XRGB8888，`-O2`）：`200.839 ms/帧`（`4.979 FPS`）。
   - C2-1a/1b（按 Vitis `boot.S` 修复 MMU + SCU + ACTLR + PL310 L2 + CR 697094）：`28.717 ms` → `25.909 ms`。
   - **C2-5 最佳组合（MMU-L1-L2 + `-O3` + NEON + 脏矩形 clean + RGB565）**：`11.601 ms/帧`（`86.200 headless FPS`，相对 C1 加速 `17.31×`，`full_screen_fill` 有效写入 `1,564.1 MB/s`，`scope` 场景 `81.201 FPS`）。
2. **操作系统与真实 LVGL 9.3 对比（C3，2160×1080，双 2160×64 partial buffer，全部 3/3 阶段 CRC PASS）**：
   - **FreeRTOS 10.x 单任务相对裸机开销极小**：`live_waveform` / `menu_interact` 仅增加 `+0.27%–0.40%`（RGB565 下裸机 `42.569 / 50.893 ms` vs FreeRTOS 单任务 `42.685 / 51.038 ms`）；叠加 1 kHz 采集任务后增量为 `+5.20%–5.31%`（`44.905 / 53.712 ms`）。
   - **RGB565 全面优于 XRGB8888**：帧缓冲减半为 `4,665,600 B`，每帧脏缓存行与 flush copy/clean 耗时明显下降。
   - **LVGL 与 RTOS 内存可控**：LVGL 堆峰值 `22,928 B`（碎片率 `≤ 1%`），FreeRTOS 1 kHz tick ISR 均值 `0.91–1.23 µs`，上下文切换均值 `0.27–0.87 µs`。
   - **架构拍板与 C4 / AMP1 实板闭环**：PS 侧正式采用 **双核 AMP（CPU0：FreeRTOS 10.x + LVGL 9.3 + 真实 `ScopeModel`/`ScopeView` + Q16 RGB565 直写与 6 类浮层裁剪；CPU1：裸机 lwIP 2.1.1 RAW + GEM0 千兆 + HTTP/WS/SCPI，共享 `0x0F000000` 1 MiB Non-Cacheable 无锁 IPC）**。实板（`2160×1080 RGB565`）4 窗格 Quad 达 **`109–110 FPS`**、单通道 **`183 FPS`**、3 窗格 + 菜单 **`310–313 FPS`**；纯 PS ARM 60 Hz 多波叠加（NEON 触发 + L1 列主序位平面）实测 `1ch×256` 达 **`97,380 waves/s`**、`1ch×1024` 达 **`22,380 waves/s`**，并发 32 MiB TCP（`536.87 Mbps`）+ 60 FPS WS 期间 CPU0 仍保持 **`233–297 FPS`**，0 错包 / 0 堆分配。详细归档见 [zynq/AMP_BENCHMARK.md](../../zynq/AMP_BENCHMARK.md)。

### 2.2 HMCAD1511 1 GSPS 信号与 DSP 链路（`dsp/`）

- 已完成无异常、无 RTTI、零动态分配的独立 C++17 库（主机 9 组单测 + 基准 + 全部 10 个 ARM 目标 `-Werror` 构建通过，`check_dsp_purity.py --strict` 扫描 23 文件 0 违规）。
- 覆盖 HMCAD1511 全部工作模式（**Quad 4×250 MSPS / Dual 2×500 MSPS / Single 1×1000 MSPS**，aggregate 1 GSPS）、LVDS 链路建模、交织核失配校准（`pl_calibration`）、边沿/脉宽触发与亚采样对齐（`trigger_engine`）、IEEE 181 风格测量（`measurements`）、浮点/双精度 FFT（`spectrum`）、列最小最大值与 Sinc 插值（`display_dsp`）以及 XC7Z020 系统资源预算模型（`system_budget`）。
- 通过 `dsp_bridge.hpp` 与 `ScopeModel::ingestExternalCapture()` 对接：当前阶段（C4）在 PS 上以 `dsp::SignalPipeline` 仿真采集槽；未来 PL 采集就绪后，只需将 DMA 槽直接封装为 `CapturedRecord` / `ExternalCaptureView` 即可无缝切换。

### 2.3 PS 千兆网口服务（N1 已验收，N2 规划面向浏览器 Web UI）

- **N1 已实板验证（`zynq/net/`，裸机单核 + MMU/L1/L2 + `-O3 -Werror` + lwIP 2.1.1 RAW，最终镜像 `661fd5d0...` Run 1/2 双跑全零错误，5 轮 Codex 审查 0 Blocker / 0 High）**：
  - 控制面 **TCP `:5025`**（SCPI-lite 文本命令，4 槽位防慢速 trickle 驱逐，RTT 均值 `514–529 µs`）；
  - 数据面 **TCP `:5026` / UDP `:5027`**（32 B 定长小端 `FreescopeWaveHeader` + 样本载荷 + 可选 CRC32）；
  - 实板吞吐：板→PC **`923.32–934.38 Mbps`**（`115–117 MB/s`），PC→板 **`336.83–341.19 Mbps`**；TCP 波形流 **`2,049–2,052 FPS`（CRC ON） / `3,934–3,939 FPS`（CRC OFF，`517 Mbps`）**；UDP 波形流在 **2k / 5k / 10k / 20k FPS** 下均严格 **0 丢包**；
  - 内存占用极低：`.text = 98.8 KiB`，全套压测 lwIP `MEM` 峰值仅 **`5.7 KiB`**，固定池与 GEM0 硬件错误计数全为 **0**。
- **网口 N2 与 AMP1 浏览器 Web 端已实板验收**：
  - 已与 CPU0 UI 以 **双核 AMP** 形态整合（`zynq/amp/`），CPU1 独占 GEM0 SPI #54（`GICD_ITARGETSR=0x02`）与独立 DMA 池（`0x08000000`）；
  - HTTP `:80` 托管零外链 gzip MXO5 操控台（`11,677 B < 16 KiB`），WebSocket `/ws` 60 FPS 推送真实 `Hmcad1511Model` WaveHeader v2 二进制流，同步支持 TCP `:5025/:5026` 供 PC 上位机直连，实机浏览器 `1440×900` 0 控制台错误并通过 DDR 帧缓冲三端逐像素核对，详见 [zynq/AMP_BENCHMARK.md](../../zynq/AMP_BENCHMARK.md)。

## 3. PS 与 PL 职责分工

| 模块 | 职责（PS 已落地 / PL 规划） | 当前状态 |
| --- | --- | --- |
| **PS（Cortex-A9 双核 AMP）** | CPU0：FreeRTOS + 共享 `ScopeModel`/`ScopeView`（LVGL 9.3 RGB565 + Q16 直写）+ `dsp/`；CPU1：裸机 lwIP 千兆网口服务（SCPI/二进制流/HTTP+WS Web UI）+ 无锁共享内存 IPC | **C1–C4 / N1–N2 / AMP1 全部实板验收通过**（Quad `109 FPS`、60 Hz 多波叠加 `97.4k waves/s`、并发 `537 Mbps` + 60 FPS WS） |
| **PL（FPGA 逻辑）** | 接收 HMCAD1511 10 对 LVDS 1 GSPS 高速数据、硬件触发/预触发环缓与抽取、AXI DMA 搬运至 DDR；以及从 DDR 读取 2160×1080 RGB565 framebuffer（约 280 MB/s @ 60 Hz）经 VDMA 输出至 LT9211C | 暂缓，随硬件定型推进；软件侧已预留 `CapturedRecord` DMA 槽抽象与对齐缓存维护接口 |
| **PS ↔ PL 接口** | AXI-Lite 控制/状态寄存器 + HP 口 AXI DMA 乒乓/环形缓冲 + 采集完成/帧同步中断 | 寄存器表与 DDR 统一内存图待 PL 启动前冻结 |

## 4. 后续重点工程问题

1. **PS 端真荧光余辉（Persistence）与 4 通道 60 Hz 叠加提速**：将已验证的 L1 列主序位平面扩展为 4-bit 亮度直方图并改为行主序/脏行合成，进一步提升 4 通道多波叠加率。
2. **PL 显示与采集接入（待硬件就绪）**：核对天马屏时序（`1080×2160` 物理面板与 `2160×1080` 逻辑画布旋转方案）、HP 口带宽余量（采集写 DDR + VDMA 读 DDR + CPU 渲染三者并发）以及 PL BRAM 荧光直方图加速。
3. **硬件外设与 CH32 USB 3.0 对接（待硬件就绪）**：落地 CH32H417WEU6 USB 3.0 固件对接已预留的 PC 上位机 `usb3_transport.cpp`，及 STM32 旋钮/前端控制总线。

详细实板数据与归档索引见 [zynq/BENCHMARK.md](../../zynq/BENCHMARK.md)、[zynq/NET_BENCHMARK.md](../../zynq/NET_BENCHMARK.md)、[zynq/AMP_BENCHMARK.md](../../zynq/AMP_BENCHMARK.md)、[zynq/ARCHITECTURE.md](../../zynq/ARCHITECTURE.md) 与 [zynq/OPTIMIZATION_LOG.md](../../zynq/OPTIMIZATION_LOG.md)。
