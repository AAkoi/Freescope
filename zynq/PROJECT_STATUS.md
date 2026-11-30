# C1 项目状态

日期：2026-11-30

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

## 硬件运行阻塞（首次扫描时）

JTAG TAP 扫描可见，但启动模式寄存器在一次 DAP 正常读取时为 `0xF800025C = 0x00000005`。FreeSDR 文档要求冷启动时把启动绑带切到 JTAG，且现有下载脚本把低四位非零视为不能进行 RAM 流程。随后重复 DAP 访问返回 `DP CTRL/STAT=0xf0000020`、`AHB AP IDR=0x00000000`，没有下载 ELF。

切换启动绑带并重新上电后，启动模式读为 0。栈地址导致的首次运行中止及后续修复保存在 [BENCHMARK.md](BENCHMARK.md)。

## 工具链

Vitis/Vivado 2022.2，ARM GCC 11.2.0，OpenOCD 0.12.0+dev，CMake 3.29.3，Ninja 1.12.1，Python 3.11.9/Pillow 10.4.0。ELF SHA-256 和构建参数见 `build/arm/build-manifest.json`。
