# Zynq 裸机任务记录

| 日期 | 步骤 | 状态 | 证据/输出 |
|---|---|---|---|
| 2026-11-30 | C1-1 调查 | 完成 | `HARDWARE.md`，`build/jtag-scan.log`，FreeSDR 文档和 XSA/HWH |
| 2026-11-30 | C1-2 基线布局和构建 | 完成 | `app/`、`bsp/`、`lvgl_port/`、`host_ref/`、`scripts/`，`scripts/build.ps1` |
| 2026-11-30 | C1-3 host_ref 场景和 CRC | 完成 | `app/scene_engine.c`，`app/expected_crc.h`，host_ref 输出 20 个 CRC |
| 2026-11-30 | C1-4 JTAG 硬件运行 | 完成 | 连续两次 PS RAM 运行均为 `BOOT_MODE=0`、`status=1`、120 帧、10/10 CRC PASS。日志及二进制回读见 [BENCHMARK.md](BENCHMARK.md)。 |
| 2026-11-30 | C1-5 性能分析 | 完成 | 已记录实测渲染和 flush 周期、有效 framebuffer 写入速率、两次运行差异及 C2/C3 实验优先级。见 [OPTIMIZATION_LOG.md](OPTIMIZATION_LOG.md)。 |
| 2026-11-30 | C2b BSP 修复与收尾 | 完成 | MMU、SCU、ACTLR、PL310 和 CR 697094 按参考顺序初始化。两处断点分别验证物理 DDR 可见性及缓存关闭状态。[架构说明](ARCHITECTURE.md) |
| 2026-11-30 | C2-1a 至 C2-5 实板测量 | 完成 | 9 组各连续运行两次，每次 10/10 CRC32 PASS、DDR 样本相符、第二断点状态清理通过。[性能、复跑差值与 ELF 清单](BENCHMARK.md#c2-实验对照与状态) |
| 2026-11-30 | C2 默认配置与主机验证 | 完成 | 默认 XRGB8888、MMU-L1-L2、`-O3`、dirty flush、NEON、DDR CRC 验证。host_ref 对照 20/20。[构建说明](docs/BUILD.md) |
| 2026-12-01 | C3 真实 LVGL 与 FreeRTOS 对比 | 完成 | 六组格式/调度组合均完成两次连续易失性实板运行，Host CRC 3/3 PASS、AHB-AP DDR 像素匹配、Breakpoint 2 teardown PASS。阶段拆分、RTOS 开销、栈/heap、复跑差与 ELF SHA-256 已归档。[C3 实板结果](BENCHMARK.md#c3-lvgl-实板结果) |
| 2026-11-30 | N1 内置示波器网口服务器基线建设 | 完成（N1 0 Blocker / 0 High） | 裸机 + MMU/L1/L2 + `-O3 -Werror` + lwIP 2.1.1 RAW（最终镜像 `661fd5d0...` / `6dea571f...`）；Run 1/2 独立实板双跑全部通过：Board→PC `923.32/934.38 Mbps`、PC→Board `336.83/341.19 Mbps`、TCP 波形 `2,049.34/2,052.44 FPS`（CRC ON）/ `3,934.29/3,938.53 FPS`（CRC OFF，`517.2 Mbps`）、未确认断连重连 50/50 CRC PASS、UDP 2k–20k FPS 严格 0 丢包（`net_work 8.3%–42.7%`）、SCPI RTT `514.4/528.7 µs`、嵌入 NUL 拒接与抗慢速 trickle 4 槽位驱逐 PASS、全部 lwIP 池 0 错误（`mem_max=5,760/5,632 B`）、0 硬件/软件错误、回复 TCP ACK 确认 + SVC `CPSR=0x60000193` + `PC=0x001005f0` + `TXGO=0` 优雅停机 PASS；历经 5 轮 Codex `gpt-6.2-sol` (`high`) 独立只读审查，Round 5 确认 N1 范围内 0 Blocker / 0 High（仅余 1 条纯 `\r` 超时边缘 Medium 留待 Phase 2 收口，另 1 条外部 High 属 C3 修改 `app/main.c`）。[计划](docs/NET_SERVER_BASELINE_PLAN.md) · [实板基线](NET_BENCHMARK.md) |

| 2026-12-01 | C4 真实示波器移植与 30/60+ FPS 实板冲刺 | 完成 | 五组实验（`c4_0`–`c4_4`）各完成两次连续易失性实板运行（共 10 跑），30/30 Host 阶段 CRC32 PASS、稳态零分配、双断点验证通过（BP1 MMU/L1/L2/SCU 全开，BP2 L1/L2/MMU/SCU enable bit 清零，SCU 原值 `0x2` 保留 DDR 地址过滤）。`c4_2`（Quad 1 GSPS）达 `110.12 FPS`（`9.08 ms`），`c4_3`（Single 1 GSPS）达 `227.43–227.69 FPS`（`4.39 ms`），物理 DDR 无损 RLE 回读（`5.125 s`）与 Host 参考逐字节一致（`0x59f83c39`）。[C4c 实板结果](BENCHMARK.md#c4c-real-scopemodel-workload-on-zynq-7020) |
| 2026-12-01 | N2 嵌入式浏览器 Web 波形端（HTTP `:80` + WebSocket + v2 帧头） | 完成（0 Blocker / 0 High） | 在 N1 裸机千兆服务器上新增零分配 HTTP `:80` + RFC 6455 WebSocket `/ws` + 96 B `WaveHeader v2` + `6,063 B` gzip `.rodata` MXO5 嵌入式前端（零 CDN，支持拖拽 `X1/X2/Y1/Y2` 光标、实时 `Vpp/Freq/RMS/Mean`、PNG/CSV 导出），关闭 N1 R5 纯 `\r` 期限项；最终镜像 `bac2e0f4...`（`.text=138,446 B`）实板 Run 1/2 全通过（60 FPS v2 波形 160/160 CRC PASS、HTTP/WS trickle 10 s 驱逐、慢客户端隔离、板→电脑 `929.85/929.84 Mbps`、TCP 波形 `3,962.9/3,948.8 FPS`、UDP 2k–20k 0 丢包、lwIP/GEM0 0 错误、`SYST:TEARDOWN` PASS），真实浏览器直连 `http://192.168.2.1/` 实测稳定 `60 FPS · 2.01 Mbps`（4,934 帧 0 丢帧、0 控制台错误），历经 2 轮只读安全复审清零全部问题。[N2 实板基线](NET_BENCHMARK.md#5-n2-嵌入式-web-波形端http-80--rfc-6455-websocket--waveheader-v2实板验证) |
| 2026-12-02 | AMP1 双核 AMP 融合（CPU0 本机 UI + CPU1 千兆网口/Web 服务 + 三端 UI 一致） | 完成（0 Blocker / 0 High） | CPU0（FreeRTOS 10.x + LVGL 9.3 + 真实 `ScopeModel`/`ScopeView` + `Hmcad1511Model` Quad 1 GSPS + RGB565 直写 + `UI-006` 菜单裁剪）与 CPU1（裸机 lwIP 2.1.1 RAW + GEM0 SPI #54 + HTTP `:80` `10,103 B` gzip MXO5 UI + WS `/ws` v2 + TCP/UDP）经 `0x0F000000` 非缓存无锁 IPC 融合；实板 Run 1/2 全通过（0 丢帧/0 错包/0 稳态分配、双核优雅停机与无损 RLE DDR 帧缓冲 CRC32 全通过）。[AMP1 实板基线](AMP_BENCHMARK.md) |
| 2026-12-02 | Phase B/C + 1:1 原生 MXO5 Web UI + 16-bit 平滑波形与 CH4 纵轴对称 | 完成（三端实机验收） | 完成 Phase B 人机工程、Phase C 64 级 NEON 数字荧光余晖与多通道 `waves/s` 深度优化（最高 `125,400 waves/s` / 4ch `10,620 waves/s`）、`ui_json` seqlock 模型驱动 1:1 原生 MXO5 Web UI（`16,252 B < 16 KiB` gzip，全套原生鼠标/滚轮/拖放分屏）、`Auto` 触发锁相 + Q16 线性插值 + `High Res / Peak Detect / Average` + WebSocket 16-bit LE 传输及 CH4 对称纵轴；DDR3 深存储记为待做项 `MEM-001`（见 [三端UI修改表](../设计文档/04_UI设计/三端UI修改表.md)）。 |
| 待定 | `MEM-001` DDR3 深存储与慢时基动态抽稀 | 待做 | 在 Zynq 512 MB DDR3 开辟 `64 kpts / 1 Mpts / 10 Mpts` 采集环，按时基联动采样率降频 + Min/Max 包络抽稀，消除慢于 `2 µs/div` 时两侧截断。 |

每组结果位于 `build/c2/<exp_name>/`、`build/c3/<exp_name>/` 及 `build/c4/<exp_name>/`，含构建清单、ELF、两次 OCM 结果、两次收尾快照和 OpenOCD 日志。日志记录启动模式、PL310、SCU、CP15 和物理 DDR 样本。
