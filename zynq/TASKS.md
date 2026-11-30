# C1 任务记录

| 日期 | 步骤 | 状态 | 证据/输出 |
|---|---|---|---|
| 2026-11-30 | C1-1 调查 | 完成 | `HARDWARE.md`，`build/jtag-scan.log`，FreeSDR 文档和 XSA/HWH |
| 2026-11-30 | C1-2 基线布局和构建 | 完成 | `app/`、`bsp/`、`lvgl_port/`、`host_ref/`、`scripts/`，`scripts/build.ps1` |
| 2026-11-30 | C1-3 host_ref 场景和 CRC | 完成 | `app/scene_engine.c`，`app/expected_crc.h`，host_ref 输出 20 个 CRC |
| 2026-11-30 | C1-4 JTAG 硬件运行 | 阻塞 | TAP 扫描成功，BOOT_MODE=`0x5` 且后续 DAP AP ID 为 0；未下载 ELF |
| 2026-11-30 | C1-5 profiling notes | 完成 | `OPTIMIZATION_LOG.md`，仅提出实验，不执行 |

每次后续硬件运行都要保留 OpenOCD 日志、ELF SHA-256、启动模式寄存器读数和两次结果结构回读。
