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

每组结果位于 `build/c2/<exp_name>/`、`build/c3/<exp_name>/` 及 `build/c4/<exp_name>/`，含构建清单、ELF、两次 OCM 结果、两次收尾快照和 OpenOCD 日志。日志记录启动模式、PL310、SCU、CP15 和物理 DDR 样本。
