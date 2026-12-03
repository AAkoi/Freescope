# Freescope

基于 **Zynq-7020 + HMCAD1511** 的开源高性能数字荧光示波器项目，包含 **Zynq 本机屏、嵌入式 Web 端、PC 原生上位机（桌面模拟器）** 三端一致的交互界面，以及独立的信号处理、存储、总线解码与 PL 逻辑基线。

[![Host regression](https://github.com/AAkoi/Freescope/actions/workflows/ci.yml/badge.svg)](https://github.com/AAkoi/Freescope/actions/workflows/ci.yml)

## 项目简介

- **硬件平台**：XC7Z020-2（双核 Cortex-A9 + PL）+ 512 MiB DDR3 + HMCAD1511（最高 1 GSPS，Quad 4×250 / Dual 2×500 / Single 1×1000 MSPS）+ 千兆网口 + CH32H417 USB 3.0 + STM32 前端/面板控制。
- **双核 AMP（`zynq/amp/`）**
  - **CPU0**：FreeRTOS + LVGL 9.3 + 真实 `ScopeModel`/`ScopeView`，2160×1080 RGB565 直写，64 级 NEON 数字荧光余晖，双 Bank 192 MiB DDR3 深存储（最高 10 Mpts）。
  - **CPU1**：裸机 lwIP 2.1.1，千兆网口 HTTP / WebSocket / SCPI，零拷贝推送 UI 状态与 16-bit 二进制波形。
- **纯 C++17 DSP 核心（`dsp/`）**：无外部依赖、稳态零堆分配，经 NumPy/SciPy 独立黄金向量校验。
- **三端同源**：Zynq 本机、Web、PC 共享同一套视图模型、配色、测量口径与波形帧协议。

## 主要功能

### 采集与显示
- **深存储**：`Auto / 4k / 64k / 1M / 10M` 点，随时基联动降采样；`500 ms/div + 10 Mpts` 全屏连续无截断；L1/L2/L3 Min/Max 金字塔，按需原始 DDR3 缩放。
- **数字荧光**：64 级余晖、`Dots` 模式、`Off / Short / Infinite`；多通道 `waves/s` 实测见 [`zynq/TASKS.md`](zynq/TASKS.md)。
- **时基与重构**：23 档 `20 ns..500 ms/div`、亚采样 `sinc` 触发锁相、8-tap Q14 `sinc(x)` 重构、环形 `Roll`、持久 `Envelope`、同步 `XY`、持久化 `Ref` 波形。

### 触发、测量与分析
- **触发**：`Edge / PulseWidth / Runt / Window / SlewRate` 五类，双门限、释抑、噪声抑制。
- **测量**：IEEE 181 直方图状态电平与整周期测量，光标，`Statistics` 分页统计，一键快加测量。
- **频谱与数学**：7 窗（含 Kaiser）`1k / 4k / 16k` 点实数 FFT，平均 / Max Hold，峰值表、谐波、THD / SNR / SINAD / SFDR / ENOB；10 种 Math 运算。
- **串行总线解码（新）**：`UART / I²C / SPI / CAN / LIN` 解码叠加、事件表与 10 Mpts 深存储搜索；Zynq 实板解码开启时 UI 保持 `107–109 FPS`。

### 存储与截图（新）
- `storage/`：littlefs 小文件系统、容量自动推导的 Flash 分区布局（32 / 64 MiB）、流式 PNG 截图、**支持中文的 PDF 报告**（TrueType 子集嵌入）、统一虚拟文件视图（板载 + STM32 SD 卡）。
- 接入三端：HTTP `/fs/*` 流式下载、SCPI `MMEM` / `HCOPY`、`Save/Recall` 文件列表。
- A/B 双启动槽与板载 Flash 驱动为规划项，需新板并解除 QSPI 写红线，见 [`zynq/docs/FLASH_FS_BASELINE_PLAN.md`](zynq/docs/FLASH_FS_BASELINE_PLAN.md)。

### 外设与链路（新）
- `link/` + `stm32/`：Zynq↔STM32 链路协议 v1（SPI / I²C 两种传输、会话重同步）与可移植 STM32 固件核心（按键 / 旋钮 / 触摸 / 前端状态机），CPU0 已接入 `Stm32LinkBridge`。
- `ch32/`：USB 3.0 协议 v3、可移植 CH32 桥接核心、虚拟设备；PC 上位机支持 10 Mpts 断点续传导出与热拔插演练。
- 真实器件寄存器序列待补充数据手册，清单见 [`stm32/docs/HARDWARE_INPUTS_NEEDED.md`](stm32/docs/HARDWARE_INPUTS_NEEDED.md)、[`ch32/docs/HARDWARE_INPUTS_NEEDED.md`](ch32/docs/HARDWARE_INPUTS_NEEDED.md)。

### PL 逻辑基线（新）
- `zynq/pl/`：HMCAD1511 LVDS 接收、触发核、深存储 DMA、荧光与 256-bin 直方图加速 RTL；Vivado 2022.2 xsim 通过，OOC 综合 `3,284 LUT / 64 RAMB36 / 0 DSP`。仅为仿真与综合基线，**尚未上板**，管脚约束待硬件定型。

---

## 三端 UI 展示

### 1. PC 原生上位机 / 桌面模拟器（C++17 + LVGL 9.3 + SDL2）
> 支持 `Sim / Mock / TCP / USB3` 多传输模式、`.fsw` 录波与离线全功能交互验证。以下为 2026-12-03 从当前代码实际渲染的截图。

**主界面**

![PC 上位机主界面](docs/images/ui-pc-main.png)

**频谱分析**（Hann 1024 点，谐波标注与 THD / SNR / SFDR / ENOB 读数）

![PC 上位机频谱](docs/images/ui-pc-spectrum.png)

**串行总线解码设置**（新增 `Bus` 菜单页）

![PC 上位机总线解码菜单](docs/images/ui-pc-bus.png)

**串行总线解码结果**（内置 Demo signal：UART 帧解码叠加、`Bus Events` 事件表，最后一帧标出 `ERR` 错误）

![PC 上位机总线解码结果](docs/images/ui-pc-bus-decode.png)

### 2. 嵌入式 Web 端（千兆网口直连，1:1 原生 MXO5 风格）
> CPU1 内置单页前端，WebSocket 实时同步控制状态与 16-bit 波形，支持 PNG / CSV 导出，新增 `Files` 文件入口。截图由当前 `index.html` 配合模拟数据渲染（2026-12-03）。

![嵌入式 Web 端 UI](docs/images/ui-web.png)

### 3. Zynq-7020 本机端（2160×1080 实机 Framebuffer）
> CPU0 FreeRTOS + LVGL 9.3 + 64 级 NEON 数字荧光余晖，4 通道分窗显示。**此图为 2026-12-02 的实板回读（最近一次），之后未再上板抓取**，新功能（总线解码、文件）的本机截图待下次实板回归时更新。

![Zynq 本机端 UI](docs/images/ui-zynq.png)

---

## 验证与工程化

- **一键回归**：`powershell -File tools/verify_all.ps1`，覆盖核心与 DSP 纯度检查（0 违规）、`163/163` 黄金向量、`model_tests` / `render_tests` / `pc_host_tests`、网口与 IPC 测试、存储测试及 ARM `-Werror` 构建。
- **CI**：[`.github/workflows/ci.yml`](.github/workflows/ci.yml) 在 Ubuntu / Windows 上跑主机侧测试（ARM 交叉编译与实板不在 CI 内）。
- **实板回归与长稳**：[`tools/hw/`](tools/hw/README.md)，仅易失性 PS RAM 运行，强制 `BOOT_MODE` 校验与干净 teardown；**项目红线：不写 QSPI / SD / EEPROM / eFuse，不下载 PL 比特流**。
- **模块化**：`scope_model` 与 `amp_cpu0_main` 已拆分为多个编译单元，拆分前后黄金向量与 DDR 帧 CRC32 逐位一致。

## 目录结构

| 目录 | 说明 |
| --- | --- |
| [`dsp/`](dsp/README.md) | 独立 C++17 信号处理库：ADC / LVDS 建模、触发、IEEE 181 测量、FFT、串行总线解码 |
| [`simulator/`](simulator/README.md) | 2160×1080 桌面模拟器与 PC 上位机（LVGL 9.3 + SDL2），共享 `ScopeModel` / `ScopeView` |
| [`zynq/`](zynq/PROJECT_STATUS.md) | Zynq-7020 双核 AMP、网口服务、Web 前端、实板基准；[`zynq/pl/`](zynq/pl/README.md) 为 PL RTL 基线 |
| [`storage/`](storage/docs/DESIGN.md) | littlefs、Flash 布局、PNG / 中文 PDF、统一虚拟文件系统、`fsrpc` 文件服务协议 |
| [`link/`](link/docs/LINK_PROTOCOL.md) | Zynq↔STM32 链路协议与仿真传输 |
| [`stm32/`](stm32/docs/HARDWARE_INPUTS_NEEDED.md) | 可移植 STM32 固件核心与 PC 仿真 |
| [`ch32/`](ch32/docs/USB3_PROTOCOL.md) | CH32 USB 3.0 协议 v3 与桥接核心 |
| [`tools/`](tools/verify_all.ps1) | 一键回归 `verify_all.ps1`、实板回归 / 长稳 `hw/` |
| [`设计文档/`](设计文档/00_项目总览/项目总览.md) | 总体架构、接口清单、UI 设计、验证计划、[任务编排](设计文档/10_任务编排/长基线任务编排.md) |

## 快速开始

```powershell
# 主机侧全量回归（需要 MinGW64 / CMake / Python 3；ARM 步骤需 Vitis 2022.2 工具链）
powershell -ExecutionPolicy Bypass -File tools/verify_all.ps1

# 桌面模拟器
freescope_simulator.exe                         # 内置仿真
freescope_simulator.exe --device tcp --host 192.168.2.1   # 连接 Zynq 板
```

浏览器访问板卡 `http://192.168.2.1/` 即可打开嵌入式 Web 端。
