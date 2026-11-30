# C1 任务记录

| 日期 | 步骤 | 状态 | 证据/输出 |
|---|---|---|---|
| 2026-11-30 | C1-1 调查 | 完成 | `HARDWARE.md`，`build/jtag-scan.log`，FreeSDR 文档和 XSA/HWH |
| 2026-11-30 | C1-2 基线布局和构建 | 完成 | `app/`、`bsp/`、`lvgl_port/`、`host_ref/`、`scripts/`，`scripts/build.ps1` |
| 2026-11-30 | C1-3 host_ref 场景和 CRC | 完成 | `app/scene_engine.c`，`app/expected_crc.h`，host_ref 输出 20 个 CRC |
| 2026-11-30 | C1-4 JTAG 硬件运行 | 完成 | 连续两次 PS RAM 运行均为 `BOOT_MODE=0`、`status=1`、120 帧、10/10 CRC PASS。日志及二进制回读见 [BENCHMARK.md](BENCHMARK.md)。 |
| 2026-11-30 | C1-5 性能分析 | 完成 | 已记录实测渲染和 flush 周期、有效 framebuffer 写入速率、两次运行差异及 C2/C3 实验优先级。见 [OPTIMIZATION_LOG.md](OPTIMIZATION_LOG.md)。 |

每次后续硬件运行都要保留 OpenOCD 日志、ELF SHA-256、启动模式寄存器读数和两次结果结构回读。
