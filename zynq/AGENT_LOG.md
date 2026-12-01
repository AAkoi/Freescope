# AGENT_LOG

调度记录。只记录实际执行过的操作。模型配置取自各任务日志开头的 Codex 启动信息，不是推测。

## 调度接口

| 项 | 实测值 |
|---|---|
| 调度方式 | 本机 Codex CLI 0.171.0-alpha.13.2，`codex exec` 后台进程，提示词从文件输入 |
| 模型 | `gpt-6.2-sol`（日志 `model:` 行） |
| 推理等级 | `xhigh`（日志 `reasoning effort:` 行，由 `-c model_reasoning_effort="xhigh"` 指定） |
| 沙箱 | `workspace-write`，工作目录 `G:\Freescope`。任务 C1 另外授权 `G:\freesdr` 和 `G:\dowmload\Vivado20222`（读取工具链和板卡资料） |
| 日志位置 | `tmp/codex-out/<任务>.log`，最后一条消息在 `<任务>_last.txt`（不入库） |

## 任务记录

| 任务 | 启动 | 范围 | 状态 |
|---|---|---|---|
| A | 2026-11-30 | 模拟器渲染、分辨率无关缩放、性能基准、平台层拆分、移植清单（`simulator/`） | 已验收，已提交 `e66a65b` |
| B | 2026-11-30 | 模拟器核心逻辑：定长容器、零分配、F1–F9 功能、测试（`simulator/`） | 已验收，已提交 `29c2d44` |
| C1 | 2026-11-30 | Zynq-7020 硬件与工具链调查、裸机工程骨架、无屏基准、JTAG 实测（`zynq/`） | 已验收，硬件运行受阻，已提交 `548efea` `37bed7a` |
| C1b | 2026-11-30 | Zynq-7020 裸机基线首次实机跑通、两次重复性采集与瓶颈排序（`zynq/`） | 已验收，已提交 `53402d7` |
| UI-2 | 2026-11-30 | 模拟器 DESIGN §7 收口（工具栏分组、虚拟键盘、Zoom、Info 通知、滑块与槽位）（`simulator/`） | 已验收，已提交 `8927460` |
| C2 | 2026-11-30 | Zynq-7020 优化实验（MMU/L1/L2、RGB565、脏矩形 clean、`-O2/-O3/-Os`、NEON）（`zynq/`） | 首次实板开 MMU 锁死 CPU0；经冷重启后由 C2b 完成 |
| C2b | 2026-11-30 | 按 Vitis 官方 `boot.S` 修复 MMU/SCU/PL310/CR 697094，并完成全部 9 组双次实板验证（`zynq/`） | 已验收，已提交 `38b3b6c` |
| C3 | 2026-12-01 | Zynq-7020 真实 LVGL 9.3 示波器 UI + FreeRTOS 10.x vs 裸机 6 组双次实板 A/B 对比（`zynq/`） | 已验收，待提交 |
| N1 | 2026-11-30 | 内置示波器网口服务器基线建设（裸机 + MMU/L1/L2 + `-O3 -Werror` + lwIP 2.1.1 RAW，`zynq/net/`） | 已完成基线验收（Run 1/2 实板双跑通过，5 轮 Codex `gpt-6.2-sol` `high` 审毕，N1 范围 0 Blocker / 0 High） |
| C4 | 2026-12-01 | Zynq-7020 真实示波器移植与 RGB565 直写冲刺（`c4_0`–`c4_4`，`zynq/c4/`） | 已验收，已提交 `da56013` |
| N2 | 2026-12-01 | Zynq-7020 嵌入式浏览器 Web 波形端（HTTP `:80` + WS `/ws` + v2 帧头，`zynq/net/`） | 已验收，已提交 `96f131e` |
| AMP1 | 2026-12-02 | Zynq-7020 双核 AMP 融合（CPU0 FreeRTOS+LVGL+真实 `ScopeModel`/`Hmcad1511Model` + CPU1 千兆网口/MXO5 Web UI + 三端 UI 一致，`zynq/amp/`） | 已验收（Run 1/2 实板双跑 + 实机浏览器三端视觉对齐 + Codex `gpt-6.2-sol` `high` 只读复审闭环 0 Blocker / 0 High） |

## 验收记录

### A（2026-11-30）

- 重建 `build-pc2` 通过，无告警失败。
- 三档比例截图：1.0 为 2160×1080、0.5 为 1080×540、0.8 为 1728×864。把原生窗口的截图按 4 倍最近邻放大，字形边缘仍是干净的单像素台阶，没有整倍缩放时的插值糊边，说明屏幕分辨率和绘制分辨率已经一致。
- `tests/render_tests.exe` 通过；模型测试此时受任务 B 正在修改的 `loadSettings` 影响，留到 B 完成后再跑。

### B（2026-11-30）

- 收尾阶段进程反复打印自身 diff、不再产生新的执行步骤，约 12 小时无新动作。代码当时已能编译并通过测试，管理侧终止进程后自行验收。
- 严格编译（`-Wall -Wextra -Wpedantic -Wconversion -Wdouble-promotion -Wshadow -fno-exceptions -fno-rtti`）无告警，`model_tests` 全部通过，`sizeof(ScopeModel)` 为 60976 字节，低于 64 KiB 预算。
- 零分配测试覆盖全部公开 getter、`advance()` 与 FFT；`render_tests` 通过；`check_core_purity.py --strict` 报告 0 违规。
- 复核模型改动：缩放时间以窗口起点为基准、数学通道参与测量、测量项单独登记为 `ConfiguredMeasurement`、图表掩码清除失效的数学通道位、`MeasurementResult` 比较支持 NaN。
- 验收后界面截图确认 Measurement 对话框、Configured 列表与结果表页签工作正常。

### C1（2026-11-30）

- 独立复核 `build/arm/benchmark.elf`：`arm-none-eabi-readelf` 给出 Machine ARM、Version5 EABI hard-float、入口 `0x100020`；SHA-256 `b8a4b052…` 与 `build/arm/build-manifest.json` 相同。
- 独立重跑 `build/host/host_ref.exe`，20 个场景 CRC 与 `BENCHMARK.md` 逐项一致，说明这些 CRC 是可复现的实际输出。
- `build/jtag-scan.log` 是真实的 OpenOCD 原始输出，含 `0x23727093` 与 `0x4ba00477`。
- 硬件运行确实没有执行：启动模式寄存器读数为 `0x5`，后续 DAP 返回 `AHB AP IDR=0`。文档没有把主机数据写成硬件数据，符合任务要求。

### C1b（2026-11-30）

- 独立核对 `build/arm/benchmark.elf` SHA-256 为 `cdb24b0441704b26588c69f8c6534c09ad6a65e0dee0f8684c86b44fc2a7a099`，与 `build/arm/build-manifest.json` 和 `BENCHMARK.md` 一致。
- 独立解析 `build/hardware-run/run-1/results.bin` 与 `run-2/results.bin` 原始二进制：两次均为 `magic=0x46534342`、`version=1`、`status=1`、`2160x1080`、XRGB8888、12 帧/场景、10/10 场景 `CRC PASS`。
- 复核全部 `zynq/` 代码 diff：`startup.S` 切 SVC 并屏蔽中断、启用 VFP/NEON、清零 `.bss`；`cache.c` 开缓存前完成 L1 D-cache clean+invalidate 与 I-cache/BTAC invalidate；`main.c` 写完结果并 clean 后触发 `bkpt #0`；`run_hardware.py` 校验 `BOOT_MODE=0`、`ps7_init` 回执、结果头和全部场景 CRC。
- 实板基线结论（MMU 关闭、DDR 绕过 D-cache、L2 关闭）：Run 1 / Run 2 全场景均值 `198.559 / 203.119 ms`（headless framebuffer `5.036 / 4.923 FPS`），`full_screen_fill` 有效写入 `59.25 / 57.76 MB/s`，两跑最大相对差 `2.508%`。验收通过，随即派发 C2。

### UI-2（2026-11-30）

- 严格编译（`-std=c++17 -fno-exceptions -fno-rtti -Wall -Wextra -Wpedantic -Wconversion -Wdouble-promotion -Wshadow`）`model_tests` 与 `render_tests` 零告警且全部通过，`sizeof(ScopeModel) = 62,816 B`（`< 64 KiB`）；此前 `scope_dialog.cpp` 的 switch 穷举告警已消除。
- `python -I simulator/tools/check_core_purity.py --strict` 报告 `0 core, 0 render violations`；`ninja -C build-pc2` 干净编译。
- 肉眼核验 7 张关键离线截图（`ui2-main.png`、`ui2-keyboard.png`、`ui2-keyboard-edit.png`、`ui2-display.png`、`ui2-saverecall-saved.png`、`ui2-info.png`、`ui2-zoom.png`），确认工具栏 6 px 纯黑分组、屏上虚拟键盘、Display 水平滑块、Save/Recall 三槽位与 Toast、Info 通知角标与浮层、Zoom 选区拉伸与窗格刻度均符合 `DESIGN.md`。验收通过并提交 `8927460`。

### C2b（2026-11-30）

- 独立脚本逐一校验 `build/c2/` 下全部 9 组实验归档（共 18 次连续实板运行）：9/9 `benchmark.elf` SHA-256 与 `build-manifest.json` 逐字节一致，18/18 `results.bin` 均为 `10/10 CRC32 PASS`，18/18 `openocd.log` 均包含物理 DDR 像素抽样核验（`FREESCOPE_FRAMEBUFFER_SAMPLE`）及第二断点缓存安全关闭确认（`FREESCOPE_TEARDOWN_L2_CTRL: 0x00000000`）。
- 独立运行 `build/host/host_ref.exe`：XRGB8888 / RGB565 共 20/20 场景 CRC 与 C1 参考完全一致。
- 实板核心跃升（2160×1080，相对 C1 基线 `200.839 ms / 4.979 FPS`）：
  - `C2-1a (MMU+L1)`：`28.717 ms`（`34.823 FPS`，`6.99×`）
  - `C2-1b (MMU+L1+L2)`：`25.909 ms`（`38.596 FPS`，`7.75×`）
  - `C2-5 NEON XRGB8888 (-O3, Dirty)`：`20.391 ms`（`49.040 FPS`，`9.85×`，`full_screen_fill` `1543.8 MB/s`）
  - `C2-5 NEON RGB565 (-O3, Dirty)`：`11.601 ms`（`86.200 FPS`，`17.31×`，`full_screen_fill` `1564.1 MB/s`，`scope` `81.201 FPS`，`partial_refresh` `462.240 FPS`）
- 验收通过并提交 `38b3b6c`。

### C3（2026-12-01）

- 独立脚本校验 `build/c3/` 下全部 6 组实验归档（裸机 / FreeRTOS 单任务 / FreeRTOS + 1 kHz 采集任务 × XRGB8888 / RGB565，共 12 次连续实板运行）：6/6 `benchmark.elf` SHA-256 与各归档 `build-manifest.json` 完全一致，12/12 `results.bin` 与 `openocd.log` 均为 `BOOT_MODE=0x0`、`3/3 阶段 Host LVGL CRC32 PASS`、AHB-AP DDR 物理像素回读匹配、Breakpoint 2 外设与缓存安全关闭通过。
- 代码复核发现并清理了 C3 过程中对既有 `app/main.c` 的多余改动（已恢复至 `38b3b6c` 状态，C3 入口独立保留在 `c3/c3_main.c`）与 `scripts/__pycache__/` 残留，并独立复跑 `scripts/build.ps1` 验证既有 C1/C2 构建与 `host_ref` 20/20 CRC 零回归。
- 核心实板 A/B 结论（2160×1080 真实 LVGL 9.3，双 2160×64 partial buffer，MMU+L1+L2+`-O3`+NEON）：
  - XRGB8888 `live / menu`：裸机 `46.458 / 57.930 ms` → FreeRTOS 单任务 `46.642 / 58.148 ms`（`+0.38%–0.40%`）→ FreeRTOS + 1 kHz 采集 `49.070 / 61.233 ms`（`+5.21%–5.31%`）。
  - RGB565 `live / menu`：裸机 `42.569 / 50.893 ms` → FreeRTOS 单任务 `42.685 / 51.038 ms`（`+0.27%–0.29%`）→ FreeRTOS + 1 kHz 采集 `44.905 / 53.712 ms`（`+5.20%–5.24%`）。
  - `idle_clock` 全部模式保持 11/12 帧零 flush；LVGL 峰值内存 `22,928 B`（碎片率 `≤1%`）；FreeRTOS 1 kHz tick ISR 均值 `0.91–1.23 µs`，上下文切换均值 `0.27–0.87 µs`。验收通过并提交。

### C4（2026-12-01）

- 正式将模拟器真实 `ScopeModel` + `ScopeView` 与 `dsp/`（`Hmcad1511Model` + `SignalPipeline` + `AcquisitionEngine` 满 1 GSPS 聚合采样率）移植到 Zynq-7020（FreeRTOS 10.x + LVGL 9.3 + RGB565 `2160×1080`）。
- 排障并修复 5 项关键问题：补齐 `FREESCOPE_CACHE_MODE=2` 启用 MMU+L1+L2+SCU、修正静态烘焙 Barlow 字体的整像素 `adv_w` 与 `-bottom` 基线 `ofs_y` 并补全 `µ`/`Ω`/`Δ`/`−`/`×` 等符号、为 `ScopeModel` 增加可选确定性时钟与 `-ffp-contract=off` 及显式帧缓冲清零以实现 Host/ARM 逐比特对齐、优化 Quad（4×250 MSPS）/Single（1×1 GSPS）真机信号档位与脏区跨度渲染器及 `idle_clock` 零刷新、并新增无损 RGB565 RLE + 原生 MPSSE AHB-AP 帧缓冲高速回读（`404,788 B`，`5.125 s`）。
- 独立脚本逐一核验 `build/c4/` 全部 5 组归档（`c4_0`–`c4_4`，共 10 次连续实板运行）：5/5 `c4_firmware.elf` / `c4_firmware.bin` / `ps_init.elf` / `host-reference.bin` SHA-256 与 `build-manifest.json` 完全一致；10/10 实板运行均为 `magic=0x344c5643`、`status=1`、`30/30` 阶段 Host CRC32 PASS、稳态堆分配 `0`、`GIC/Timer` 全部停止；BP1 快照全部确认 MMU/L1/BP/L2/SCU 使能（`sctlr=0x08c5187d`、`l2=0x1`、`scu=0x3`），BP2 快照全部确认 MMU/L1/L2 与 SCU enable bit 清零（`sctlr=0x08c50078`、`l2=0x0`、`scu=0x2` 保留 `ps7_init` DDR 地址过滤位）。
- 独立逐字节校验 `c4_2_hw_framebuffer.bin`（解码 `4,665,600 B`，CRC32 `0x59f83c39`，SHA-256 `f0ca7bb3...`）与 `host-reference.bin` 完全一致，并双图目视核验 `c4_2_hw_framebuffer.png` 与 `c4_2_host_ref.png` 排版、图标、字体、4 通道波形与 6 px 分组黑缝全部无误。
- 核心实板成绩（2160×1080 RGB565 headless DDR FPS，Run 1 / Run 2）：
  - `C4-0`（LVGL PARTIAL，Quad 1 GSPS）：`live` `125.596 / 125.595 ms`（`7.96 / 7.96 FPS`），`menu` `144.352 / 144.328 ms`（`6.93 / 6.93 FPS`），FreeRTOS 峰值堆 `7.91 MiB`。
  - `C4-1`（LVGL DIRECT + 原生 RGB565 波形全重绘，Quad 1 GSPS）：`live` `50.458 / 50.507 ms`（`19.82 / 19.80 FPS`，`2.49×`），`menu` `60.675 / 60.724 ms`（`16.48 / 16.47 FPS`），峰值堆降至 `138 KiB`。
  - `C4-2`（Direct Dirty-Span Fast-Path，Quad 4×250 MSPS = 1 GSPS）：`live` **`9.081 / 9.081 ms`**（p95 `9.109 / 9.120 ms`，**`110.12 / 110.12 FPS`**，`13.83×`，100% ≤ 16.67 ms，0 LVGL flush，0 背景拷贝），`menu` `32.389 / 32.370 ms`（`30.87 / 30.89 FPS`），`idle` `45 µs`（1 次 `130×84` 时钟 flush）。
  - `C4-3`（Direct Dirty-Span Fast-Path，Single 1×1 GSPS 全宽 2160 px）：`live` **`4.397 / 4.392 ms`**（p95 `4.435 / 4.438 ms`，**`227.43 / 227.69 FPS`**，`28.6×`，100% ≤ 16.67 ms），`menu` `25.206 / 25.212 ms`（`39.67 / 39.66 FPS`），`idle` `44 µs`。
  - `C4-4`（Regime B，同核 FreeRTOS 高优先级实时 `dsp::SignalPipeline` + UI 渲染，Quad 1 GSPS）：渲染循环 `live` **`9.098 / 9.094 ms`**（**`109.91 / 109.96 FPS`**，100% ≤ 16.67 ms），单帧软件 ADC 仿真耗时 `63.206 / 63.339 ms`（独立统计），峰值堆 `171 KiB`。
- 零回归核验：严格编译 `model_tests` 与 `render_tests` 零告警全通过（`sizeof(ScopeModel) = 63,224 B` Host / `55,064 B` ARM），`check_core_purity.py --strict` 0 违规，`ninja -C simulator/build-pc2` 干净，`zynq/scripts/build.ps1` 20/20 CRC PASS，未触碰 `dsp/` 及平行 N1 网口文件。验收通过并提交。

### N1 复核提交与 N2 嵌入式 Web 波形端（2026-12-01）

- 独立复核 N1 裸机千兆网口基线（`build_net.ps1` `-Werror` + `net_proto_tests` PASS，Run 1/2 实板归档三哈希绑定一致）并独立提交 `31b38f8`。
- 在 N1 基础上实现并验收 **N2 嵌入式浏览器 Web 波形端**：
  - 新增纯零分配 C 协议与服务端模块 `ws_proto.[ch]`、`web_server.[ch]`、`web/index.html`、`web/build_web_assets.py` -> `web_assets.[ch]`（`17,102 B` 原始 MXO5 单页前端 gzip-9 压缩为 `6,063 B` 驻留 `.rodata`，零 CDN），实现 HTTP `:80`（`/`、`/health`、`/api/status`、`404`/`405`/`431`）与 RFC 6455 WebSocket `/ws`（Text 复用 SCPI-lite + `STATE?` JSON 同步，Binary 直推 96 B `WaveHeader v2` 60 FPS 波形流 + 慢客户端背压独立丢旧帧）。
  - 同步收口 N1 Round 5 遗留的纯 `\r` 未完成行 10 s 期限 Medium，并在实板修复 `web_recv` `tcp_recved()` 先于 `tcp_close()` 顺序、`WEB_CONTROL_QUEUE_SLOTS=8`、异常中断后 CPU0 侧 GIC/GEM0/PL310 启动清理等问题。
  - 经 2 轮独立只读安全审查（Round 1 & Round 2 均 **0 Blocker / 0 High**）关闭全部 Medium/Low（WS 半帧 10 s 绝对期限驱逐、规范 16 B Base64 Key 与逗号分隔 `Connection` token、`uint64_t` 帧长移位、overflow-safe `parse_decimal`、RFC 6455 Close 状态码校验、前端拖拽 `X1/X2/Y1/Y2` 光标与实时 `Δt`/`1/Δt`/`ΔV`、四通道实时 `Vpp/Freq/RMS/Mean` 与 `Depth` 下拉框同步）。
  - 最终镜像 `bac2e0f4...`（`.text = 138,446 B`）连续两轮真机实测（`build/net_n2/run-{1,2}/`）全部 PASS：板→电脑 `929.85 / 929.84 Mbps`、电脑→板 `359.65 / 345.98 Mbps`、TCP 波形 `2,052.3 / 3,962.9 FPS`（R1）与 `2,047.7 / 3,948.8 FPS`（R2）、UDP 2k–20k FPS 0 丢包、SCPI RTT `512.7 / 525.9 µs`、WS 60 FPS v2 波形 160/160 帧 CRC32 PASS、纯 `\r` / HTTP / WS trickle 10 s 驱逐与慢客户端隔离全通过、lwIP 峰值 `5,632 B`（0 错误）、GEM0 0 错误、`SYST:TEARDOWN` 干净停机。
  - 真实浏览器直连 Zynq-7020 `http://192.168.2.1/` 实测验证：稳定 `60 FPS · 2.01 Mbps` 连续接收 `4,934` 帧（0 丢帧、0 控制台错误、lwIP 峰值 `928 B`），拖拽光标与四通道实时测量均目视验收通过；`zynq/scripts/build.ps1` 20/20 CRC 零回归。验收通过并提交。

## 管理侧已核实的事实

- 版本管理：`G:\Freescope` 已初始化 git，作者和提交者为用户本人身份（取自 `G:\freesdr\freesdr-fw` 的本地配置），提交信息不含 AI 名称或协作者行。外部私有仓库 `AAkoi/Freescope`（visibility=private）已创建，基线提交已推送。
- 厂商手册 `MXO5_UserManual_en_15.pdf` 受版权保护且体积大，已列入 `.gitignore`，不入库。
- 工具链：Vitis 2022.2 位于 `G:\dowmload\Vivado20222\Vitis\2022.2`，含 `xsct`、`hw_server` 和 `gnu\aarch32\nt\gcc-arm-none-eabi`。OpenOCD 位于 `G:\dowmload\openocd\bin`。
- JTAG：板载 FT2232H（VID 0403 PID 6010）已被电脑枚举。Xilinx `hw_server` 没有发现目标（`targets` 为空），因为这个适配器没有 Xilinx 专用身份。用户已有的 OpenOCD D2XX 桥接流程（`G:\freesdr\freesdr-fw\scripts\check_freesdr_jtag.ps1`）扫描的结果不明，需要任务 C1 确认。
- 没有执行过任何下载、复位或写 Flash 操作。管理侧只做了只读枚举和一次 `hw_server` 启动（已关闭）。

## 待办的调度

1. 验收 A 和 B 的输出，编译、跑测试、截图，再分别提交。
2. 验收 C1 的调查文档和基线数据，再决定 C2（优化实验）和 C3（FreeRTOS 对比）的任务内容。
