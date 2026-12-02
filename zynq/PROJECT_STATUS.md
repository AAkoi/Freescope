# Zynq 裸机项目状态

日期：2026-12-02

## 已完成

- 已复核 `ps7_parameters.xml`、`ps7_init.c/.h`、XSA/HWH、FPGA 利用率报告、MIO/DDR/LVDS 文档和 JTAG 流程。
- 已用用户指定的原生 D2XX bridge 扫描 JTAG，实际看到 PL TAP `0x23727093` 和 ARM DAP `0x4ba00477`。原始日志为 `build/jtag-scan.log`。
- 已建立 `app`、`bsp`、`lvgl_port`、`host_ref`、`scripts`、`docs` 目录。ARM `benchmark.elf`、`ps_init.elf` 和 host_ref 均可由一个 PowerShell 命令构建。
- 已生成 XRGB8888/RGB565 的十个共享场景、Barlow 位图、主机 CRC 参考和固定结果结构。
- 已验证 ARM ELF 为 ARM32、hard-float，OpenOCD 从 DDR `0x00100000` 的复位向量进入 `_start`。

## 2026-11-30 C1-4 与 C1-5 完成

- 两次连续 D2XX OpenOCD PS RAM 运行均记录 `BOOT_MODE=0x00000000`、`AHB AP IDR=0x44770001` 和 `ps7_init` 返回 0。CPU0 均以 Supervisor 模式停在 `0x001004c4`，结果头 `magic=0x46534342`、`status=1`，各完成 10 个场景、每场景 12 帧，CRC32 各 10/10 PASS。见 [BENCHMARK.md](BENCHMARK.md)。
- 本次 `-O2`、XRGB8888 的 `benchmark.elf` SHA-256 为 `cdb24b0441704b26588c69f8c6534c09ad6a65e0dee0f8684c86b44fc2a7a099`。Run 1 和 Run 2 的全场景平均 headless framebuffer 帧时间为 198.559 和 203.119 ms，分别为 5.036 和 4.923 FPS。
- C1-5 已用硬件渲染和 flush 周期完成瓶颈排序。基线 MMU 关闭，DDR 数据访问绕过 D-cache，L2 控制寄存器为 0。C2 首项实验是 DDR Normal WB-WA 映射及 L1/L2 缓存，具体对照测量见 [OPTIMIZATION_LOG.md](OPTIMIZATION_LOG.md)。

## C2b 实板验证

- 已按 Vitis 2022.2 参考顺序修复 MMU、SCU、ACTLR 和 PL310 初始化，加入 CR 697094 的 `SLCR_L2C_RAM` 设置，以及第二断点的缓存关闭验证。[架构说明](ARCHITECTURE.md)
- 九组实验各完成两次连续 PS RAM 运行。每次均为 10/10 CRC32 PASS，物理 DDR 像素匹配，第二断点确认 MMU、I/D cache、SCU 与 PL310 关闭。逐场景数据、复跑差、C1 加速比、`.text` 和 ELF SHA-256 均已归档。[实板数据](BENCHMARK.md#c2-实验对照与状态)
- `scripts/build.ps1` 默认采用最快的 XRGB8888 配置，即 MMU-L1-L2、`-O3`、dirty flush、NEON 与 DDR CRC 验证。实测为 20.391 ms/帧、49.040 headless FPS，相对 C1 加速 9.849204 倍。主机两种像素格式合计 20/20 CRC 与 C1 参考相符。[构建说明](docs/BUILD.md)
- C3 已完成真实 LVGL 9.3 scene 的六组实板 A/B 测量，覆盖裸机、FreeRTOS 单渲染任务、FreeRTOS + 1 kHz 采集负载，以及 XRGB8888/RGB565。每组两次连续易失性运行，均为 3/3 phase CRC PASS、AHB-AP DDR 像素匹配和 Breakpoint 2 cache/MMU teardown PASS。[C3 结果](BENCHMARK.md#c3-lvgl-实板结果)
- 实测裸机到 FreeRTOS 单任务 active phase 增量为 0.27%至 0.40%。同核 acquisition task 相对 FreeRTOS 单任务增加 5.20%至 5.31%。所有 active phase 的 30 FPS 预算通过率为 0%，idle phase 有 11/12 帧零 flush。FPS 为 headless DDR 指标。[架构结论](OPTIMIZATION_LOG.md#c3-裸机与-freertos-架构结论)
- 复跑 `scripts/build.ps1` 成功，ARM `benchmark.elf` 与 `ps_init.elf` 完成构建，`host_ref` 输出两种格式 20/20 CRC。[构建说明](docs/BUILD.md)

## C1 首次扫描记录

JTAG TAP 扫描可见，但启动模式寄存器在一次 DAP 正常读取时为 `0xF800025C = 0x00000005`。FreeSDR 文档要求冷启动时把启动绑带切到 JTAG，且现有下载脚本把低四位非零视为不能进行 RAM 流程。随后重复 DAP 访问返回 `DP CTRL/STAT=0xf0000020`、`AHB AP IDR=0x00000000`，没有下载 ELF。

切换启动绑带并重新上电后，启动模式读为 0。栈地址导致的首次运行中止及后续修复保存在 [BENCHMARK.md](BENCHMARK.md)。

## 工具链

Vitis/Vivado 2022.2，ARM GCC 11.2.0，OpenOCD 0.12.0+dev，CMake 3.29.3，Ninja 1.12.1，Python 3.11.9/Pillow 10.4.0。ELF SHA-256 和构建参数见 `build/arm/build-manifest.json`。

# C4 status

All five C4c ARM and Host targets built. Ten volatile Zynq-7020 runs completed both breakpoints with 30/30 phase CRC matches and zero steady-state allocations. The prebuilt quad and single fast paths reached 110.12 and 227.43–227.69 headless DDR FPS. The physical quad framebuffer matched the Host byte for byte. The SCU enable bit cleared at teardown, with raw readback `0x2` against the requested `0x0`. [C4c results](BENCHMARK.md#c4c-real-scopemodel-workload-on-zynq-7020)

## N1 / N2 嵌入式网口服务器与 Web 波形端

- N1 裸机千兆网口基线（`31b38f8`）与 N2 嵌入式浏览器 Web 波形端（HTTP `:80` + RFC 6455 WebSocket `/ws` + 96 B `WaveHeader v2` + `6,063 B` gzip `.rodata` MXO5 单页应用）均已完成真机双跑验证与 2 轮独立只读安全审查（0 Blocker / 0 High）。
- 最终镜像 `bac2e0f4...`（`.text = 138,446 B`）实板 Run 1/2 全部通过：板→电脑 `929.85 / 929.84 Mbps`、TCP 波形 `3,962.93 / 3,948.76 FPS`、UDP 2k–20k FPS 严格 0 丢包、SCPI RTT `512.7 / 525.9 µs`、60 FPS WS v2 波形 160/160 帧 CRC32 PASS、真实浏览器直连 `http://192.168.2.1/` 稳定 `60 FPS · 2.01 Mbps`（4,934 帧 0 丢帧、0 错误），且全套 lwIP 固定池与 GEM0 硬件错误全为 0、`SYST:TEARDOWN` 干净停机。见 [NET_BENCHMARK.md](NET_BENCHMARK.md)。

## AMP1 双核 AMP 融合（CPU0 真实示波器 UI + CPU1 千兆网口/Web 服务）

- 已在 Zynq-7020 上完成真双核 AMP 合体部署与三端 MXO5 UI 一致性验证：CPU0（FreeRTOS 10.x + LVGL 9.3 + 真实 `ScopeModel`/`ScopeView` + `Hmcad1511Model` Quad `4×250 MSPS` + RGB565 直写 + `UI-006` 菜单遮挡裁剪）与 CPU1（裸机 lwIP 2.1.1 RAW + GEM0 SPI #54 + HTTP `:80` + WS `/ws` + TCP/UDP）通过 `0x0F000000` 双核无锁非缓存 IPC 协同运行。
- 经独立只读安全与 AMP 并发审查并闭环全部 High/Medium 后，实板 Run 1/2 全通过：4 窗格端到端 UI **`86–109 FPS`**、3 窗格 + 菜单 **`184–313 FPS`**、并发 32 MiB TCP（`554.62 / 536.87 Mbps`）+ 双路 60 FPS WS 下 0 丢帧/0 硬件错误/0 稳态分配、双核优雅停机与无损 RLE DDR 帧缓冲 CRC32 全通过。见 [AMP_BENCHMARK.md](AMP_BENCHMARK.md)。

## Phase B / Phase C / 1:1 原生 MXO5 Web 端与波形精密化（2026-12-02）

- **Phase B（人机工程）**：落地 MXO5 数字+SI 单位小键盘、`AutoSet`/`Single` 顶栏、右缘 `T` 标与 `Y1/Y2` 直拖、`Statistics < 1/N >` 分页、23 档时基（`20 ns..500 ms/div`）及 PC 快捷键。
- **Phase C（数字荧光余晖 + 多通道 `waves/s`）**：实现 64 级 NEON 数字荧光 LUT、离散 `Dots` 模式与 6 类浮层裁剪，实机四窗格 `2160×1080` 达 `OFF+VEC 101 FPS` / `OFF+DOTS 210 FPS` / `SHORT DPO 43.4 FPS` / `INF DPO 103 FPS`；多通道压测刷新至 `1ch×256pt 125,400 waves/s`、`1ch×1024pt 29,520 waves/s`、`4ch×512pt 10,620 4-ch waves/s`、`4ch×1024pt 4,200 4-ch waves/s`、`4ch×1024pt 4-Level DPO 2,220 4-ch waves/s`。
- **1:1 原生 MXO5 Web UI & 16-bit 平滑波形**：新增 `amp_ipc` `12 KiB` 无锁 seqlock `ui_json` 共享视图模型与 CPU1 零拷贝推送，将 `zynq/amp/web/index.html`（`16,252 B < 16 KiB` gzip）重构为与 PC/本机 1:1 一致的原生 MXO5 界面与全套鼠标/滚轮/拖拽交互；校准 4 核采集管线并启用 `Auto` 触发锁相 + Q16 线性插值 + `High Res / Peak Detect / Average` + WebSocket `sample_format=1` 16-bit LE（5000 级/格），同步归零 `CH4` 默认偏移实现四通道对称纵轴；DDR3 深存储（`MEM-001`）已登记为下一阶段待做项。
