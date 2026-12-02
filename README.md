# Freescope

基于 **Zynq-7020 + HMCAD1511** 的开源高性能数字荧光示波器项目，包含 **Zynq 本机屏、嵌入式 Web 端、PC 原生上位机（桌面模拟器）** 三端一致的交互界面与信号处理核心。

## 项目简介

- **硬件平台**：Xilinx XC7Z020-2（双核 Cortex-A9 + PL）+ 512 MiB DDR3 + HMCAD1511（1 GSPS，支持 4×250 / 2×500 / 1×1000 MSPS）+ 千兆以太网（GEM0）+ CH32H417WEU6 USB 3.0 + STM32 前端/面板控制。
- **双核 AMP 架构（`zynq/amp/`）**：
  - **CPU0**：FreeRTOS + LVGL 9.3 + 真实 `ScopeModel` / `ScopeView`，支持 2160×1080 RGB565 直写与 64 级 NEON 数字荧光余晖（4 窗格实测 `OFF+VEC 101 FPS`、`OFF+DOTS 210 FPS`、`SHORT DPO 43.4 FPS`）。
  - **CPU1**：裸机 lwIP 2.1.1 + 千兆网口 HTTP / WebSocket / SCPI 服务，零拷贝推送 `ui_json` 与 16-bit 二进制波形流。
- **纯 C++17 DSP 核心（`dsp/`）**：无外部依赖、稳态零堆分配，涵盖触发引擎、IEEE 181 测量、7 窗函数 FFT 频谱与显示抽取。
- **三端统一协议与模型**：Zynq 本机端、Web 端与 PC 上位机共享同一套视图模型、通道配色、触发/测量口径与波形帧协议。

---

## 三端 UI 展示

### 1. Zynq-7020 本机端（2160×1080 实机 Framebuffer）
> CPU0 FreeRTOS + LVGL 9.3 + 64 级 NEON 数字荧光余晖，4 通道分窗显示。

![Zynq 本机端 UI](docs/images/ui-zynq.png)

### 2. 嵌入式 Web 端（千兆网口直连，1:1 原生 MXO5 风格）
> CPU1 内置单页前端（gzip < 16 KiB），通过 WebSocket 实时同步控制状态与 16-bit 波形流，支持直接导出 PNG 与 CSV。

![嵌入式 Web 端 UI](docs/images/ui-web.png)

### 3. PC 原生上位机 / 桌面模拟器（C++17 + LVGL 9.3 + SDL2）
> 支持 `Sim / Mock / TCP / USB 3.0（预留）` 多传输模式、`.fsw` 录波以及离线全功能 UI 交互验证。

![PC 上位机 UI](docs/images/ui-pc-host.png)

---

## 目录结构

| 目录 | 说明 |
| --- | --- |
| [`dsp/`](dsp/README.md) | 独立无依赖 C++17 信号处理与 HMCAD1511 采集建模库 |
| [`simulator/`](simulator/README.md) | 2160×1080 桌面交互模拟器与 PC 上位机双模式工程 |
| [`zynq/`](zynq/PROJECT_STATUS.md) | Zynq-7020 双核 AMP、LVGL 移植、千兆网口及硬件验证工程 |
| [`设计文档/`](设计文档/00_项目总览/项目总览.md) | 总体架构、软件接口清单、UI 设计、验证计划与 Flash 基线规划 |
