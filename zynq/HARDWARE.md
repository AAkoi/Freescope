# Zynq-7020 硬件与工具链基线

调查日期为 2026-11-30。下文把板上实际读回、归档工程参数和仅来自文档的内容分开写出。JTAG 扫描没有下载 PL 位流。

## 处理器、时钟和 DDR

| 项目 | 记录 | 证据 |
|---|---|---|
| 器件 | XC7Z020，CLG400，速度等级 `-1` | `freesdr-fw/docs/fpga-reports/system_top_utilization_placed.rpt:8`；`freesdr-fw/docs/移植记录.md:20` |
| PS_CLK | 33.333333 MHz | `freesdr-fw/build/fsbl/ps7_parameters.xml:28`；`freesdr-fw/docs/移植记录.md:28` |
| ARM PLL / CPU | ARM PLL 1333.333 MHz，APU 外设频率 666.666666 MHz，CPU 分频为 2 | `freesdr-fw/build/fsbl/ps7_parameters.xml:7,25-27` |
| DDR PLL | 1600 MHz，DDR 分频 4 | `freesdr-fw/build/fsbl/ps7_parameters.xml:34,39` |
| FCLK | FCLK0 100 MHz，FCLK1 200 MHz，FCLK2/3 未启用 | `freesdr-fw/build/fsbl/ps7_parameters.xml:79-102` |
| 现场时钟交叉检查 | 归档实测记录报告 FCLK0 约 99.87/99.90 MHz、FCLK1 约 199.74/199.80 MHz；这是已有时钟诊断记录，不是本次基准运行 | `freesdr-fw/docs/hwtest/PS与PL时钟及PHY单独实测-2026-10-26.md:11-23` |
| DDR 器件配置 | MT41K256M16，DDR3，16 bit，4096 Mbit，row 15、column 10，ECC disabled，400 MHz，DDR3_1066F，CL7/CWL6 | `freesdr-fw/build/fsbl/ps7_parameters.xml:527-586` |
| DDR 物理容量 | 用户资料与硬件测试文档记录单片 256M×16，即 512 MiB | `freesdr-fw/docs/移植记录.md:20-22`；`freesdr-fw/docs/hwtest/DDR3与AD9361实测-2026-10-28.md:7-16` |

DDR 理论峰值带宽按 `400 MHz × DDR 双沿 × 16 bit / 8` 计算为 **1.6 GB/s（十进制，理论值）**。这不是本次图形基准的实测带宽，也没有扣除刷新、仲裁、读写转换和缓存影响。单帧写入量为 XRGB8888 的 9,331,200 字节，RGB565 的 4,665,600 字节。

## 缓存、MMU、OCM 和计时器

- 既有 DDR 实测程序明确写出在 OCM 执行，MMU、I-cache、D-cache 关闭，测试覆盖 `0x00100000–0x1FFFFFFF`。证据为 `freesdr-fw/docs/hwtest/DDR3与AD9361实测-2026-10-28.md:7-16`。
- 本基准的启动代码把向量表放在 DDR `0x00100000`，启动后只设置 Cortex-A9 I-cache、D-cache 和 branch prediction 位，没有建立页表，因此 MMU 保持关闭。缓存清理使用 CP15 `DCCMVAC`，代码在 `bsp/cache.c`。
- 用户的无串口芯片探针文档固定 OCM 结果区为 `0x00020000`、长度 `0x1000`，并说明程序和栈位于低地址 OCM。证据为 `freesdr-fw/docs/JTAG无串口芯片检测.md:88`。本工程沿用 `0x00020000` 结果地址，最终 ELF 代码位于 DDR `0x00100000` 以上。
- Zynq-7000 的 OCM 为 256 KB，分 192 KB（`0x00000000`）和 64 KB（`0xFFFC0000`）两段。此前文档未给出该数值；2026-11-30 的首次硬件运行证实了低地址别名只覆盖前 192 KB：栈顶设为 `0x0003f000` 时，`0x0003efdc` 的写入触发数据中止（`DFSR 0x1808`、`DFAR 0x0003efdc`）。结果区 `0x00020000` 位于 192 KB 以内，仍有效；栈已改为 DDR `0x00200000`。
- `ps7_init.h:97-101` 给出全局计时器寄存器 `0xF8F00200/204/208`。全局计时器按 CPU 频率的一半计数，本工程使用 `333333343 Hz`，每帧同时记录 GTC 周期和换算后的微秒。

## PS 外设和 MIO

| 外设 | 配置 | 证据 |
|---|---|---|
| QSPI | MIO1..6，单路 x4，200 MHz 外设时钟 | `freesdr-fw/build/fsbl/ps7_parameters.xml:423-425`；`freesdr-fw/docs/硬件测试固件.md:23` |
| UART1 | MIO12..13，115200；实际板上串口方向/可用性仍有历史异常记录 | `freesdr-fw/build/fsbl/ps7_parameters.xml:520`；`freesdr-fw/docs/硬件测试固件.md:15`；`freesdr-fw/docs/烧录步骤.md:55-59` |
| GEM0 | MIO16..27，MDIO/MDC MIO52..53，GEM0 enabled | `freesdr-fw/build/fsbl/ps7_parameters.xml:55-62`；`freesdr-fw/docs/硬件测试固件.md:16` |
| USB0/USB3320 | ULPI MIO28..39，RESET MIO46，60 MHz | `freesdr-fw/build/fsbl/ps7_parameters.xml:599-600`；`freesdr-fw/docs/硬件测试固件.md:19` |
| SD0 | 文档记录 MIO40..45、CD MIO47，当前导出的 PS 参数中 SD0 disabled | `freesdr-fw/docs/硬件测试固件.md:21`；`freesdr-fw/build/fsbl/ps7_parameters.xml:390-424` |
| SPI0 | EMIO，AD9361 控制通路依赖 PL 设计 | `freesdr-fw/build/fsbl/ps7_parameters.xml:450-456`；`freesdr-fw/docs/JTAG无串口芯片检测.md:61` |
| GPIO | PS GPIO MIO 组存在，EMIO 18 bit；图形基准不访问外设 GPIO | `freesdr-fw/build/fsbl/ps7_parameters.xml:111-115` |

## PL、AXI 和 DMA

当前导出的 `system.hwh`/XSA 对应的是 AD9361 数据设计。它包含 `axi_ad9361`、`axi_ad9361_adc_dma`、`axi_ad9361_dac_dma`、`axi_tdd_0_tdd_core`、`axi_cpu_interconnect` 和 FIR/打包模块。证据为 `zynq/system.hwh:852-887,1242-1277` 和利用率报告 `freesdr-fw/docs/fpga-reports/system_top_utilization_placed.rpt:243-263`。

- ADC DMA 是 64-bit master，连接 PS `S_AXI_HP1`，寄存器基地址 `0x7C400000`。证据为 `zynq/system.hwh:1011-1058,1174-1236`。
- DAC DMA 是 64-bit master，连接 PS `S_AXI_HP2`，寄存器基地址 `0x7C420000`。证据为 `zynq/system.hwh:1401-1443,1549-1625`。
- `S_AXI_HP1`、`S_AXI_HP2` 启用，`S_AXI_HP0`、`S_AXI_HP3` 未启用，每个 HP 数据宽度为 64 bit。证据为 `freesdr-fw/build/fsbl/ps7_parameters.xml:469-470,616-634`。
- PS `M_AXI_GP0` 为 32-bit master，AXI-Lite 外设地址包括 `axi_ad9361` `0x79020000`、ADC DMA `0x7C400000`、DAC DMA `0x7C420000` 和 TDD `0x7C440000`。证据为 `zynq/system.hwh:419,887,1277` 及提取出的地址块。
- 当前 HWH 中没有 `axi_vdma` 实例，也没有视频输出 IP。图形基准只使用 PS CPU 对 DDR 的访问，不使用这些 AD9361 DMA，也不使用 PL 位流。

利用率报告给出的当前设计余量为 LUT `53200-11542=41658`，寄存器 `106400-20763=85637`，Block RAM tile `140-2=138`，DSP `220-72=148`。这些是报告层面的剩余资源，不等同于任意位置都可用的连续资源。证据为 `freesdr-fw/docs/fpga-reports/system_top_utilization_placed.rpt:35-40,106-120`。

## LVDS Bank 和显示边界

- Bank34 为 2.5 V，承载全部 32 根 AD9361 LVDS 引脚和 16 个 RF 单端控制/SPI 引脚。Bank13 也为 2.5 V，承载 5 个 RF 控制 GPIO。证据为 `freesdr-fw/docs/hardware/Bank供电.md:10-15`。
- 本任务不配置、不约束、不驱动 AD9361 LVDS 引脚，也不下载 `system_top.bit`。显示后端只写 DDR framebuffer，未来 LT9211C/MIPI DSI 路径不在本次实现范围内。
- 现有资料只说明产品方向为 Zynq LVDS → LT9211C → MIPI DSI，没有给出可用于本基准的 LT9211C 寄存器表或已验证显示时序。相关细节列为未知项。

## JTAG 实测状态

电脑端 Inventory 文件显示 FT2232H `VID_0403 PID_6010`，A/B 两个接口状态为 OK，证据为 `freesdr-fw/build/jtag/usb-inventory.json:109-138`。本次按用户资料指定的原生 D2XX → OpenOCD remote_bitbang 流程执行，原始输出保存在 `build/jtag-scan.log`：

```text
JTAG tap: zynq_pl.bs tap/device found: 0x23727093 (Xilinx, part 0x3727, version 0x2)
JTAG tap: zynq.cpu tap/device found: 0x4ba00477 (ARM, part 0xba00, version 0x4)
```

`0x23727093` 与文档预期 `0x03727093` 的差异只在版本位，配置使用 `-ignore-version`。扫描只证明 TAP 可访问，没有初始化 DDR、下载 ELF 或写持久存储。

### 2026-11-30 第二次扫描（用户切换启动绑带后）

用户把启动绑带切到 JTAG 并重新上电后再次扫描，TAP 与 DAP 均可访问：

```text
Native CPU JTAG IDCODE=0x4ba00477
DP CTRL/STAT=0xf0000000
AHB AP IDR=0x44770001
BOOT_MODE 0xF800025C = 0x00000000
MIO boot pins 0xF8000258 = 0x00400002
```

启动模式寄存器低四位为 0，满足 FreeSDR 文档规定的冷启动 JTAG 条件，DAP 也返回了有效的 IDR。**这一状态下的易失性下载可以执行，但本次尚未执行**：管理侧调用 `scripts/run_hardware.ps1` 时被运行环境的权限检查拒绝（Remote Shell Writes），板卡上没有写入任何内容。

首次扫描时的阻塞记录保留如下，供对照：`0xF800025C = 0x00000005`，`0xF8007080 = 0x30800100`，之后的 DAP 访问返回 `DP CTRL/STAT=0xf0000020`、`AHB AP IDR=0x00000000`。证据为当次工具输出和 `freesdr-fw/docs/硬件测试固件.md:42`、`freesdr-fw/docs/烧录步骤.md:57-59`。

## 工具链和编译选项

| 工具 | 实际版本/路径 |
|---|---|
| Vitis/XSCT | `G:\dowmload\Vivado20222\Vitis\2022.2`；XSCT 命令行为 2022.2 |
| Vivado | v2022.2，Build 3671981，IP Build 3669848，`vivado.bat -version` |
| ARM GCC | `arm-none-eabi-gcc.exe`，实际版本输出 `arm-xilinx-eabi-gcc.exe (GCC) 11.2.0` |
| OpenOCD | xPack 0.12.0+dev-02228-ge5888bda3-dirty，2025-10-04-22:44 |
| CMake/Ninja | CMake 3.29.3，Ninja 1.12.1 |
| Python/PIL | Python 3.11.9，Pillow 10.4.0 |

ARM 构建使用 `-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O2`，并支持同一脚本的 `-O3`、`-Os` 比较，另有 `-fno-exceptions -fno-rtti -ffreestanding -fno-builtin`。代码链接起点为 DDR `0x00100000`，结果区为 OCM `0x00020000`，栈顶为 DDR `0x00200000`，framebuffer 约定为 4 KiB 对齐的 DDR `0x10000000`。证据为 `bsp/linker.ld`、`scripts/build.ps1` 和构建产物 `build/arm/benchmark.elf`。

工具版本原始输出保存在 `build/toolchain-versions.txt`。

## Unknown, needs the user

- 启动绑带的物理开关/电阻位置和当前低四位之外的完整采样值。当前寄存器读数为 `0x5`，文档只记录用户平时使用 QSPI，不能代替对绑带的目视确认。
- OCM 实际容量、当前板上电压和 DDR VREF/VTT。工程参数要求 Bank502 1.5 V，文档明确实板需确认 1.5 V/1.35 V，见 `freesdr-fw/docs/hardware/Bank供电.md:15,45-51`。
- UART1 物理 TX/RX 方向和可用性。现有资料记录过串口方向异常，本基准不依赖 UART。
- JTAG DAP 在最近一次扫描后的不稳定状态。需要用户冷断电、切换 JTAG 启动并重上电后再执行本工程脚本。
- AD9361 LVDS 的板级等长、阻抗、数据眼和 LT9211C/MIPI DSI 的器件时序/寄存器。图形基准不触碰这些信号。
