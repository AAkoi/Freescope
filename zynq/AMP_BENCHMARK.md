# Zynq-7020 双核 AMP（CPU0 本机 UI + CPU1 千兆网口/Web 服务）实板基准报告

**日期**：2026-12-02  
**硬件平台**：Xilinx Zynq-7020（双核 Cortex-A9 @ 666.67 MHz，512 MiB DDR3，GEM0 千兆以太网 + RTL8211E PHY `0x001cc870`，冷 JTAG 易失性 PS RAM 下载，`BOOT_MODE & 0xF == 0`）  
**安全边界**：零 QSPI/SD/EEPROM/eFuse 写入、零 PL bitstream 加载、零 AD9361/LVDS 操作、仅 Clause 22 MDIO 访问。

> **FPS 口径说明**：文中 CPU0 UI FPS 为无屏 DDR RGB565（`2160×1080`）端到端帧率（含真实 `Hmcad1511Model` 采集注入 + `ScopeModel`/`ScopeView` + RGB565 直写 + IPC 波形发布），不等同于物理屏刷新率。

---

## 1. 双核 AMP 架构与物理内存划分

| 核心 / 区域 | 地址区间 | 缓存属性 | 职责 |
|---|---|---|---|
| **CPU0 固件（FreeRTOS 10.x + LVGL 9.3 + `ScopeModel`/`ScopeView` + `Hmcad1511Model`）** | `0x00100000`–`0x02FFFFFF`（47 MiB，含栈 `0x02F00000`–`0x02FC0000`） | Normal WB-WA | 真实 4 通道 `4×250 MSPS`（1 GSPS）示波器 UI、`2160×1080` RGB565 直写、菜单遮挡裁剪（`UI-006`）；拥有 SCU/PL310/GICD 启停与私有定时器 IRQ #29 |
| **CPU1 固件（裸机 lwIP 2.1.1 RAW + GEM0 + HTTP/WS/SCPI）** | `0x04000000`–`0x04FFFFFF`（16 MiB，IRQ 栈 `0x04F00000`、SVC 栈 `0x05000000`） | Normal WB-WA（共享 PL310 PA 维护） | 千兆 GEM0 驱动（SPI #54 独占路由 `GICD_ITARGETSR=0x02`）、HTTP `:80`（`10,103 B` gzip MXO5 UI）、RFC 6455 WS `/ws`（WaveHeader v2）、TCP `:5025/:5026`、UDP `:5027` |
| **CPU1 GEM0 DMA 描述符 / 缓冲** | `0x08000000`（1 MiB NC）+ `0x08100000`（15 MiB WB-WA） | Strongly-Ordered / WB-WA（L1+PL310 PA 维护） | 零拷贝 GEM0 RX/TX 描述符与收发帧池 |
| **双核无锁 IPC 共享区** | `0x0F000000`–`0x0F0FFFFF`（1 MiB） | 双核统一 `NORMAL_NON_CACHEABLE`（`0x11C12`） | CPU1→CPU0 16 槽 SPSC 遥控命令队列 + CPU0→CPU1 3 槽 seqlock 实时波形/状态快照（`dmb sy` 内存屏障） |
| **CPU0 物理帧缓冲 / 背景 / RLE 导出区** | `0x10000000`（FB）/ `0x10500000`（BG）/ `0x11000000`（RLE 8 MiB） | Normal WB-WA | `2160×1080` RGB565 帧缓冲、背景缓存与停机无损 RLE 导出 |
| **OCM 遥测区** | `0x00020000`（CPU0 128 B）/ `0x00020080`（CPU1） | `NORMAL_NON_CACHEABLE` | 启动/运行/停机寄存器快照与错误码 |

---

## 2. 最终归档镜像清单（后复审最终版）

构建命令：`powershell -ExecutionPolicy Bypass -File zynq/scripts/build_amp.ps1`  
清单文件：[amp-build-manifest.json](build/amp/amp-build-manifest.json)

| 产物 | `.text` / 体积 | SHA-256 |
|---|---|---|
| `amp_cpu0_ui.elf` | `.text = 1,287,985 B`, `.data = 145,358 B`, `.bss = 20,251,568 B` | `a2dcd2bf2ad41092d723055d657bba71ff94d9386fb10dcddb171de9e471f11f` |
| `amp_cpu0_ui.bin` | `1,433,412 B`（原生 MPSSE 下载 ~35.2 s，逐字节回读校验通过） | `8bf189929b2e0e5415ed0bcc8a17bbc6f381febb5d2a0e981e7361d546701ced` |
| `amp_cpu1_net.elf` | `.text = 149,526 B`, `.data = 22 B`, `.bss = 3,413,116 B` | `e64c8537a3bb1efbbd5e64bdb9fcc3e783ba777d6b2c71243237f6ea03cde551` |
| `amp_cpu1_net.bin` | `149,552 B`（原生 MPSSE 下载 ~3.66 s，逐字节回读校验通过） | `eed465da5e98827f2e36a3cdbdfe9a3ed8ec61557f1a26ad63a5c416c00a5fcf` |
| `ps_init.elf` | — | `9ddab0d0b74462233493a86fc1cc8f8ff65dedc5402fcd2d72019aa089f1451f` |
| 嵌入式 MXO5 Web 页（`zynq/amp/web/index.html`） | 原始 `32,022 B` → gzip `10,103 B`（零外链 CDN，`<16 KiB`） | — |
| 主机 IPC 单元测试 `amp_ipc_tests` | PASS（`-Wall -Wextra -Wpedantic -Wshadow -Werror`） | — |

---

## 3. 实板 Run 1 / Run 2 复测数据（绑定上方最终 SHA-256）

归档目录：`zynq/build/amp/run-1/` 与 `zynq/build/amp/run-2/`

| 指标 | Run 1 实测 | Run 2 实测 | 说明 / 结论 |
|---|---|---|---|
| **双核就绪握手** | `cpu0=0xa4900001` / `cpu1=0xa4910001` | `cpu0=0xa4900001` / `cpu1=0xa4910001` | OpenOCD SMP 双核原子启动，100% 稳定 |
| **ICMP Ping（50 包）** | `50/50` 0% 丢包 | `50/50` 0% 丢包 | 1000 Mbps Full Duplex（PHY `0x001cc870`） |
| **HTTP `/` + `/health` + `/api/status`** | PASS（gzip `10,103 B`） | PASS（gzip `10,103 B`） | `mem_max = 1,696 / 1,312 B`（并发峰值 `6,048 / 6,432 B`） |
| **CPU0 4 窗格 Quad（`4×250 MSPS`）端到端 UI FPS** | **`86 FPS`**（mean `11.584 ms`, p95 `12.010 ms`） | **`86 FPS`**（mean `11.599 ms`, p95 `12.012 ms`） | 含实采注入 + LVGL + RGB565 直写 + IPC 发布（同时已有浏览器 WS 连入） |
| **WS 真实 `Hmcad1511Model` WaveHeader v2 流** | `160/160` 帧（`57.22 FPS`，0 跳序，100% CRC32 PASS） | `160/160` 帧（`57.20 FPS`，0 跳序，100% CRC32 PASS） | 累计发送 `2,581 / 2,557` 帧，`ws_frames_dropped = 0` |
| **非法命令负向校验** | 3/3 拒接（`ERR`） | 3/3 拒接（`ERR`） | `CH1:STATE MAYBE` / 尾随脏参数均拒接，不改状态 |
| **跨核遥控（7 条命令修改 CPU0 `ScopeModel`）** | `Rev 7 → 13` 全生效 | `Rev 7 → 13` 全生效 | `CH1=500 mV/`、`CH4 OFF`（3 窗格）、`500 ns/div`、`TRIG=C2`、Cursor/Meas/Menu ON |
| **并发压测：32 MiB TCP + 双路 60 FPS WS + CPU0 UI** | TCP **`554.62 Mbps`**（`0.484 s`），WS `51/51` CRC PASS，CPU0 **`145–185 FPS`**（前 `184` / 后 `182 FPS`） | TCP **`536.87 Mbps`**（`0.500 s`），WS `52/52` CRC PASS，CPU0 **`145–177 FPS`**（前 `188` / 后 `183 FPS`） | 并发满压下 CPU0 仍保持 >145 FPS 真实渲染，远超 60 FPS 目标 |
| **硬件/内存/分配错误计数** | `hw_errors=0`, `rx/tx_drops=0`, `mem/pbuf/seg/pool_err=0`, `steady_heap_allocs=0` | `hw_errors=0`, `rx/tx_drops=0`, `mem/pbuf/seg/pool_err=0`, `steady_heap_allocs=0` | 全链路零丢包、零错包、稳态零堆分配 |
| **双核优雅停机（`SYST:TEARDOWN`）** | `cpu1_parked=1`, `cpu0_parked=1`, `SCTLR=0x08c50078`, `ACTLR=0`, `SCU=0x2`, `L2=0`, `GICD/GICC/Timer=0`, `TXGO=0` | 同左，全部寄存器 PASS | CPU1 先刷栈出 PL310 再关 MMU 停靠，CPU0 确认 `cpu1_parked=1` 后关共享资源 |
| **停机无损 RLE DDR 帧缓冲回读校验** | `341,532 B` RLE，解码 `4,665,600 B`，CRC32 逐字节一致 | `341,532 B` RLE，解码 `4,665,600 B`，CRC32 `0xfb89a3af` 逐字节一致 | `amp_hw_framebuffer.png` 无残影、无菜单穿透 |

---

## 4. 三端 UI 一致性实机验收（PC 共享核 == Zynq 本机 DDR == 浏览器 Web UI）

- **实机联测会话**（`zynq/build/amp/live-ui/`）：浏览器以 `1440×900` 直连 `http://192.168.2.1/`：
  - 初始 2×2 四窗格实测 **`UI 86 FPS · WS 60 FPS`**、`Drops 0`、`1000M · 0 err · 0 alloc`、**0 控制台错误**。
  - 在浏览器端实时点击 `Measure`、`Add Cursor`、`☰ Menu`，通过离散下拉框设定 `C1 = 500 mV/div`、`Time/div = 500 ns/div`、`Trigger = C2` 并取消勾选 `C4`，SmartGrid 动态重排为 3 窗格，`Rev 7 → 15`，稳态 **`UI 187 FPS · WS 60 FPS`**（`5.35 ms`、`Drops 0 · Seq 8665`、`Δt = 1.50 µs`、`1/Δt = 666.67 kHz`）。
  - 随即执行 `SYST:TEARDOWN --dump-framebuffer`（CPU0 共渲染 `29,967` 帧，`steady_heap_allocs = 0`），将实机浏览器截图与 Zynq 物理 `2160×1080` RGB565 DDR 帧缓冲（`zynq/build/amp/live-ui/amp_hw_framebuffer.png`）并排视觉比对：**MXO5 配色、三段式布局、3 窗格重排、垂直标尺幅度、触发标记、光标差值、实测结果表与菜单遮挡裁剪（`UI-006`）完全一致**。

---

## 5. 独立只读安全与 AMP 并发审查记录

- **审查工具**：Codex CLI (`gpt-6.2-sol`, `model_reasoning_effort="high"`, `-s read-only`)，覆盖全部 23 个 AMP 及关联文件。
- **发现与闭环**（初始 `0 Blocker / 1 High / 2 Medium / 1 Low` → 全部 High/Medium 已闭环并完成 Run 1/2 复测）：
  - **High（已闭环）**：`amp_cpu0_main.cpp` 在等待 `cpu1_parked` 超时后不再关闭共享 `GICD/PL310/SCU`，改为仅停本核 Timer/GICC、置 `error_code = 1` 并安全停靠。
  - **Medium 1（已闭环）**：`cpu1_main.c` 在 `netif_add` 及服务初始化失败路径补齐 `gem0/gic/cache` 清理并置位 `teardown_req = 1`、`cpu1_parked = 1`。
  - **Medium 2（已闭环）**：`amp_cpu0_main.cpp` 严格校验 `CHx:STATE` 仅接受 `ON`/`OFF`，所有 `sscanf` 命令增加 `%n` 拒绝尾随字符（实机 3/3 负向用例验证通过）。
  - **Low（设计保留）**：`zynq/amp/CMakeLists.txt` 中 Vitis lwIP/FreeRTOS 路径均为可覆盖 CMake Cache 默认值（与 `zynq/c4`、`zynq/net` 保持一致）。
