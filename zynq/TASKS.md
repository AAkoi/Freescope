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
| 2026-11-30 | C3 真实 LVGL 与 FreeRTOS 对比 | 待测 | 固定 UI、输入、显示缓冲和计时方法，分别测裸机 LVGL 与 FreeRTOS。[测量计划](OPTIMIZATION_LOG.md#c3-测量计划) |
| 2026-11-30 | N1 内置示波器网口服务器基线建设 | 计划已建立 / 待实施 | Phase 1 采用裸机 + MMU/L1/L2 + `-O3` + lwIP 2.1.1 RAW（JTAG 易失性 RAM 加载 + 千兆直连实测），代码由后台 Codex `gpt-6.2-sol` (`high`) 审核；Phase 2 与 C3 联动做 FreeRTOS A/B 对比。[实施计划](docs/NET_SERVER_BASELINE_PLAN.md) |

每组结果位于 `build/c2/<exp_name>/`，含构建清单、ELF、两次 OCM 结果、两次收尾快照和 OpenOCD 日志。日志记录启动模式、PL310、SCU、CP15 和物理 DDR 样本。
