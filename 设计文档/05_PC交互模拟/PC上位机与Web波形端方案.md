# PC 上位机（USB 3.0）与浏览器 Web 波形端方案

**状态：架构方案定稿（2026-12-01）**

## 1. 总体定位与双通道分工

Freescope 对外提供千兆网口（Zynq PS GEM0）与 USB 3.0（CH32H417WEU6）两条 PC 链路，两者**定位互补、协议统一、不重复造轮子**：

| 通道 | 承载软件形态 | 核心场景 | 关键诉求 |
| --- | --- | --- | --- |
| **千兆网口（Zynq PS GEM0）** | **浏览器直连 Web 波形端**（板载 HTTP + WebSocket，基于 N1 演进） | 插网线/连局域网，浏览器打开 `http://<设备IP>/` 即看实时波形、远程调参、抓图导出 | **零安装、跨平台**（Windows/Linux/macOS/平板手机即开即用）、稳定 30–60 FPS |
| **USB 3.0（CH32H417WEU6）** | **PC 原生上位机**（直接基于现有 `simulator/` 扩展双模式） | 高吞吐连续波形流、深存储拉取、高速录盘、离线大点数 FFT / 协议分析 | **高带宽、零拷贝接收、操作体验与本机屏幕 100% 一致** |

---

## 2. PC 原生上位机（USB 3.0）：可以直接改模拟器吗？

**结论：完全可以，而且是最优路线——不是另写一套 Qt/Electron，而是把现有 `simulator/` 升级为“一码双模式（本地模拟 / USB 3.0 真机）”上位机。**

### 2.1 为什么现有模拟器天然适合改造成 USB 3.0 上位机

1. **外部真实采样入口已经现成**：[scope_model.hpp](../../simulator/src/scope_model.hpp) 已经实现 `ScopeModel::ingestExternalCapture(const ExternalCaptureView&)`（支持 4 通道 Q8.8 采样、可选峰检测 `maximumSamples` 双轨、采样率、每码电压、偏置、触发时间与测量快照），且全程零堆分配。原本 C4 用它接 `dsp::SignalPipeline`，PC 上位机可以直接用同一个接口接 USB 3.0 收到的真机帧。
2. **UI 与交互已经成熟且与本机 100% 一致**：2160×1080 MXO5 风格布局、SmartGrid 分图/拖放、F1–F9 全功能、屏上虚拟键盘、Zoom、Info 通知、分辨率无关像素缩放均已验收完成。用户在本机屏和电脑上位机上零学习成本。
3. **可直接复用 `dsp/` 释放 Zynq 算力**：`dsp/` 是独立的无依赖 C++17 库。USB 3.0 把高速原始样本送到 PC 后，上位机可直接用 PC 多核 CPU 跑大点数 FFT、IEEE 181 测量、高阶滤波和深存储分析，不受 Zynq Cortex-A9 算力限制。

### 2.2 改造为 USB 3.0 上位机必须补齐的 4 个核心模块

为了既好用又不破坏 Zynq 共用核心的零分配/纯度门禁，不能在 `ScopeModel`/`ScopeView` 里直接硬写 USB 代码，而应采用**外挂后端 + 双模式切换**架构：

```text
┌─────────────────────────────────────────────────────────────────────────┐
│                       PC 原生上位机（基于 simulator/）                    │
│                                                                         │
│  ┌───────────────────────┐   ┌───────────────────────────────────────┐  │
│  │  现有共享核心（零改动）  │   │  新增桌面真机宿主层 pc_host/（隔离编译）  │  │
│  │  - ScopeModel (<64KiB)│◄──┤  1. ITransport 抽象                    │  │
│  │  - ScopeView + LVGL   │   │     ├─ MockUsbTransport（离线联调/单测） │  │
│  │  - dsp/（深存储分析）   │   │     ├─ Usb3Transport（libusb/WinUSB） │  │
│  └───────────▲───────────┘   │     └─ TcpDebugTransport（可选连 N1）  │  │
│              │               │  2. 异步 I/O 线程 + SPSC 无锁帧环缓      │  │
│    主线程 60Hz│               │     多队列异步 Bulk IN URB 持续收流     │  │
│  ingestExternalCapture()     │  3. ControlSync（命令下发 & 真机状态回读）│  │
│  + 监听用户配置变更           │  4. Recorder / Exporter（深存储录盘/导出）│  │
│              │               └───────────────────────────────────────┘  │
└──────────────┴──────────────────────────────────────────────────────────┘
```

1. **异步 USB 3.0 接收线程 + 无锁环形缓冲（防卡 UI、防丢包）**
   - LVGL + SDL 主循环负责约 60 Hz 画面刷新与交互，**绝不能阻塞在 USB 读调用上**；
   - 独立 I/O 线程通过 `libusb-1.0`（或 Windows 原生 WinUSB）预提交多组异步 Bulk IN URB（如 8–16 个 256 KiB–1 MiB 缓冲区），完成一个立刻重新挂回队列，维持 USB 3.0 满速吞吐；
   - 帧解析器校验 `FreescopeWaveHeader` 后写入 SPSC（单生产者单消费者）无锁帧环缓：UI 主线程每帧只取最新一帧喂给 `model.ingestExternalCapture()`，而需要录盘时 I/O 线程可把完整连续帧旁路写入独立落盘队列。
2. **控制面双向同步（避免“本地假状态”）**
   - 离线模拟模式下，用户点击 UI 直接生效于本地 `ScopeModel`；
   - 切到 `USB 3.0 Live` 模式后，宿主层监听 `ScopeModel` 参数变更（或记录 `revision` 差异），将通道/时基/触发/耦合等变更编码为控制命令发往 Zynq；同时接收板端回传的真实生效状态与硬件参数，避免界面显示“50 Ω / 100 mV/div”而真机未切换。
3. **严格隔离桌面能力，保住嵌入式纯度门禁**
   - 所有新增代码（USB 驱动封装、线程、录盘、连接状态管理、命令行参数 `--device usb` / `--device mock`）放在 `simulator/src/platform_*` 或独立 `pc_host/` 目录；
   - **严禁**把 `libusb`、`<thread>`、`<mutex>`、`<fstream>` 引入 Zynq 共享核心文件，确保 `check_core_purity.py --strict` 维持 `0 core, 0 render violations`、`sizeof(ScopeModel) < 64 KiB`。
4. **界面最小增量改造**
   - 复用现有顶部状态栏 `Info` 通知与底部/顶栏状态提示，仅增加轻量的“数据源/设备连接徽标”（`SIM` / `USB 3.0 Connected · 420 MB/s` / `Disconnected`）以及高速原始流录盘/深存储导出入口，不破坏原有 MXO5 布局。

> **关于未来是否需要换 Qt/WebView 外壳**：在完成上述双模式后，日常示波器操作、实时波形与基础测量/FFT 均已闭环；仅当后期需要大量多窗口独立面板（如同时弹多个协议解码表格、长时趋势图、脚本 IDE）时，才值得考虑用 Qt 做外框，现阶段直接改模拟器投入产出比最高。

---

## 3. 网口方向：浏览器直接看波形（Embedded Web Scope UI，N2）

N1 实板基线已证明 Zynq-7020 PS GEM0 + lwIP 2.1.1 具备极高带宽与极低内存占用（板→PC `923–934 Mbps`，TCP 波形 `2,049–3,938 FPS`，lwIP 峰值仅 `5.7 KiB`）。在此基础上升级为**板载浏览器直连波形端**代价非常小、体验最好。

### 3.1 总体架构

```text
浏览器（Chrome / Edge / Safari / 平板，零安装）
  │
  ├─ HTTP GET  http://192.168.2.1/          ──► 返回固件内置 gzip 单页应用（~60–120 KiB）
  │                                             (HTML + Vanilla JS + Canvas 2D/WebGL2)
  └─ WebSocket ws://192.168.2.1/ws
       ├─ Text Frame   ◄──► 复用 N1 SCPI-lite 文本命令 / JSON 状态快照（改参数、Run/Stop、查状态）
       └─ Binary Frame ◄─── 复用 N1 32 B FreescopeWaveHeader + 样本载荷（浏览器 ArrayBuffer 零拷贝解析）

自动化脚本 / VISA / Python（保持向后兼容）
  ├─ TCP :5025  SCPI-lite 控制面（保留 N1 原样）
  ├─ TCP :5026  二进制波形流（保留 N1 原样）
  └─ UDP :5027  高频广播波形流（保留 N1 原样）
```

### 3.2 Zynq 板端设计要点（轻量化、零堆分配）

1. **嵌入式静态资源服务（HTTP `:80`）**：
   - 前端打包为单个 `index.html.gz`（含内联 CSS/JS，控制在 `100 KiB` 以内，编译期经 Python 脚本生成 `const uint8_t web_index_gz[]` 放入 `.rodata`）；
   - HTTP 解析仅需处理 `GET /`、`GET /ws`（Upgrade 握手）及健康检查接口，使用固定连接槽（例如最多 4 个并发 HTTP/WS 连接），复用 N1 已经过 5 轮审查的静默/慢速 trickle 驱逐机制，杜绝内存泄漏。
2. **极简 RFC 6455 WebSocket（复用 `:80/ws`）**：
   - 握手仅需 SHA-1 + Base64（总代码约 200 行无分配 C）；
   - **Text 帧**直接喂入 N1 现有的 `freescope_scope_proto` SCPI 解析器（无需写第二套控制协议）；
   - **Binary 帧**在 N1 现有 32 B `FreescopeWaveHeader` + 波形载荷前加 2–4 字节 WebSocket 帧头即可直接 `tcp_write(..., 0u)` 零拷贝发送；
   - **自带背压限流**：当某浏览器标签页消费偏慢导致 `tcp_sndbuf()` 不足时，直接跳过该浏览器的旧波形帧（保持始终推最新帧），绝不拖慢 Zynq 本机显示与采集任务。
3. **带宽与算力开销极低**：
   - 典型浏览器显示流：**4 通道 × 2,048 点（或 4,096 点）× 1 B × 60 FPS ≈ 0.5–1.0 MB/s（4–8 Mbps）**，尚不足 N1 实测吞吐（`930 Mbps`）的 **1%**；
   - 即使按全画布压缩显示包（每像素列 min/max 双轨：4 通道 × 1,000 列 × 2 B × 60 FPS ≈ `480 KB/s`），在千兆网口和 Wi-Fi 局域网下都能轻松跑满 60 FPS。

### 3.3 浏览器前端设计要点（快、轻、离线可用）

- **零外部 CDN 依赖**：所有资源自包含于 Zynq 固件，实验室纯内网/网线直连即可打开。
- **高性能渲染**：
  - 使用 `ws.binaryType = "arraybuffer"`，通过 `DataView` 直接读取 32 B 帧头，`Int8Array` / `Int16Array` 零拷贝映射波形区；
  - 背景网格层（静态 Canvas）与波形层（动态 Canvas 2D / WebGL2）分离，`requestAnimationFrame` 驱动 60 FPS 刷新；
  - 配色严格沿用 [ui_theme.hpp](../../simulator/src/ui_theme.hpp) 的 MXO5 深色主题与通道颜色（黄/绿/青/红），视觉与本机高度统一。
- **实用功能优先**：
  - 顶部状态栏（连接状态、实时 FPS、丢帧计数、Run/Stop/Single/AutoSetup）；
  - 右侧折叠控制栏（CH1–CH4 开关与档位、时基、触发源/沿/电平、显示模式、采样深度）；
  - 内置光标测量、实时基础测量读数（Vpp/Freq/RMS/Mean）、浏览器本地一键导出 PNG 截图与 CSV 波形。

---

## 4. 统一波形帧协议演进建议（网口 WebSocket 与 USB 3.0 共用）

目前 N1 的 [scope_proto.h](../../zynq/net/scope_proto.h) 中 32 B `FreescopeWaveHeader`（`version = 1`）包含序号、时间戳、通道掩码、格式、点数和 CRC32，但尚未携带每通道垂直定标和采样率（当时为纯压测信号）。建议在 `version = 2`（向后兼容 v1）中追加一个定长 64 B 的 `FreescopeWaveMeta`（或每通道 16 B 通道头）：

- 全局采集参数：`sample_rate_hz`（uint64）、`trigger_offset_ps`（int64）、`acq_mode`、`decimation`；
- 每通道参数：`volts_per_code_uv`（float/int32）、`offset_uv`（int32）、`coupling_flags`（DC/AC/50Ω/BW）；
- **收益**：
  - 浏览器前端拿到帧就能直接标出真实电压刻度（V/div）和时间刻度（ns/div），不需要额外轮询；
  - PC USB 3.0 上位机拿到帧就能直接填满 `ExternalCaptureView`，零转换成本喂给 `ScopeModel::ingestExternalCapture()`。

---

## 5. 推进路线（与当前 C4 任务零冲突）

| 阶段 | 工作内容 | 硬件依赖 |
| --- | --- | --- |
| **阶段 1（可立即离线并行）** | 1. 编写 Web 波形端单页前端 + Python Mock WebSocket 服务端（严格按 32 B `FreescopeWaveHeader` 推流，本机浏览器直接体验 60 FPS 波形与控制）；<br>2. 在独立目录设计并验证 `FreescopeWaveHeader v2` 协议编解码器 + PC 端 `ITransport` / `MockUsbTransport` 原型（待 C4b 完成后合入 `simulator/` 双模式）。 | **无硬件依赖** |
| **阶段 2（C4b 验收后）** | 1. 推进 N2：在 Zynq PS 上合并 FreeRTOS + lwIP，加入 HTTP `:80` + WebSocket `/ws`，实板实现浏览器插网线直看波形；<br>2. 将 `simulator/` 接入双模式切换（默认离线模拟，`--device mock/tcp/usb` 接入外部流）并通过全部回归门禁。 | 仅需现有 Zynq-7020 开发板 + 网线 |
| **阶段 3（CH32 硬件就绪后）** | 补齐 `Usb3Transport`（libusb/WinUSB 异步多队列 Bulk）对接 CH32H417WEU6，实测 USB 3.0 持续流与深存储导出。 | 需 CH32H417WEU6 实板 |
