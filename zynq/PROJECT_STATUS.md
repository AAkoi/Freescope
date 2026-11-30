# C1 项目状态

日期：2026-11-30

## 已完成

- 已复核 `ps7_parameters.xml`、`ps7_init.c/.h`、XSA/HWH、FPGA 利用率报告、MIO/DDR/LVDS 文档和 JTAG 流程。
- 已用用户指定的原生 D2XX bridge 扫描 JTAG，实际看到 PL TAP `0x23727093` 和 ARM DAP `0x4ba00477`。原始日志为 `build/jtag-scan.log`。
- 已建立 `app`、`bsp`、`lvgl_port`、`host_ref`、`scripts`、`docs` 目录。ARM `benchmark.elf`、`ps_init.elf` 和 host_ref 均可由一个 PowerShell 命令构建。
- 已生成 XRGB8888/RGB565 的十个共享场景、Barlow 位图、主机 CRC 参考和固定结果结构。
- 已验证 ARM ELF 为 ARM32、hard-float，入口 `0x00100020`，代码位于 DDR 第一 MiB 以上。

## 2026-11-30 更新：启动绑带已切到 JTAG

重新扫描后 `BOOT_MODE 0xF800025C = 0x00000000`、`AHB AP IDR = 0x44770001`，此前记录的阻塞已解除。易失性运行尚未执行：`scripts/run_hardware.ps1` 在管理侧被运行环境权限检查拒绝，板卡未写入。恢复方式见 `docs/BUILD.md` 的硬件运行一节，或由用户在 PowerShell 中直接执行。

## 硬件运行阻塞（首次扫描时）

JTAG TAP 扫描可见，但启动模式寄存器在一次 DAP 正常读取时为 `0xF800025C = 0x00000005`。FreeSDR 文档要求冷启动时把启动绑带切到 JTAG，且现有下载脚本把低四位非零视为不能进行 RAM 流程。随后重复 DAP 访问返回 `DP CTRL/STAT=0xf0000020`、`AHB AP IDR=0x00000000`，没有下载 ELF。

因此本轮没有硬件图形数据，没有生成硬件 benchmark 表，也没有把 headless FPS 写成显示 FPS。要继续硬件运行，用户需要断电、把板卡启动绑带设为 JTAG、重新上电并保持 USB1 接 FT2232H A 通道，然后先重新执行 `scripts/scan_jtag.ps1`，再执行 `scripts/run_hardware.ps1`。该流程不写 QSPI/SD/EEPROM/eFuse，也不下载 PL 位流。

## 工具链

Vitis/Vivado 2022.2，ARM GCC 11.2.0，OpenOCD 0.12.0+dev，CMake 3.29.3，Ninja 1.12.1，Python 3.11.9/Pillow 10.4.0。ELF SHA-256 和构建参数见 `build/arm/build-manifest.json`。
