# C1 与 C2 实板基准

## 主机构建参考

`host_ref` 已在 2160×1080 上运行十个场景，每场景 12 帧，并为 XRGB8888、RGB565 各生成一个 CRC32。CRC 来源是与 ARM 目标共用的 `app/scene_engine.c`，不是硬件测量。

| 场景 | XRGB8888 CRC32 | RGB565 CRC32 |
|---|---:|---:|
| full_screen_fill | `0x75b92390` | `0x17e1a18f` |
| rectangles | `0xda462236` | `0x3e8e925f` |
| image_blit | `0xf8b886fe` | `0x343ec260` |
| text | `0xf81c515f` | `0x2bac3134` |
| alpha_blend | `0x70543150` | `0x96df0e11` |
| moving_image | `0x52466c7c` | `0xce50f57e` |
| partial_refresh | `0xc6135cb9` | `0x6c6e4c7c` |
| full_refresh | `0x043f8acf` | `0xf6a1653c` |
| animated_multi_widget | `0xcd1a06b4` | `0xd4a1d9a0` |
| scope（等效波形+网格） | `0x9da9a1f1` | `0x5cca1ffb` |

## 硬件运行记录

### 2026-11-30 第一次运行（用户执行）：在栈上数据中止，无数据

JTAG 链、halt、`ps_init.elf` 与 `benchmark.elf` 的加载都已完成，目标进入 Abort 模式：

```text
[zynq.cpu0] target halted in ARM state due to debug-request, current mode: Abort
cpsr: 0x80000197 pc: 0x001017a4
[zynq.cpu0] Data fault registers        DFSR: 00001808, DFAR: 0003efdc
```

`DFSR 0x1808` 表示写访问引起的同步外部中止，`DFAR 0x0003efdc` 紧邻当时的栈顶 `0x0003f000`。Zynq-7000 的 256 KiB OCM 分为 192 KiB（`0x00000000`）和 64 KiB（`0xFFFC0000`）。栈落在低地址别名的未译码区间。上面保留了当时的日志摘录，原日志路径已用于正式 Run 1。

该次运行在场景开始前中止。随后管理侧将栈顶移到 DDR `0x00200000` 并重建 `benchmark.elf`。

### 2026-11-30 C1b 启动排查

- 移栈后的诊断停在异常处理器 `0x001017a4`，CPU0 为 Undefined instruction 模式，结果头已初始化，10 个场景的帧数均为 0。旧 ELF 反汇编显示场景循环入口 `0x00100098` 使用 `vmov.i32`，当时启动代码尚未开放 CP10/CP11 或设置 `FPEXC.EN`。
- 共享启动代码现在先切到 SVC、屏蔽 IRQ/FIQ、启用 hard-float 所需的 VFP/NEON，再清零 `.bss`。启动缓存前清理并失效 L1 数据缓存，失效 L1 指令缓存和分支预测器。
- 结果块用 `status=0` 表示运行中，`status=1` 表示全部场景已写入。OpenOCD 对运行中的 Cortex-A9 读取结果地址时返回 `target not halted`。C1 脚本在结果发布后的 `bkpt` 停机读取 `0x00020008` 并校验场景帧数和 CRC，当时的等待上限为 600 秒。

## 正式运行来源

- 构建经过 ARM clean，使用 Vitis 2022.2 的 ARM GCC 11.2.0，参数为 `-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O2`，XRGB8888，2160×1080，每场景 12 帧。Vivado v2022.2（Build 3671981）提供 PS 配置。CMake 3.29.3、Ninja 1.12.1、Python 3.11.9、Pillow 10.4.0。工具版本见 `build/toolchain-versions.txt`。
- `benchmark.elf` SHA-256 为 `cdb24b0441704b26588c69f8c6534c09ad6a65e0dee0f8684c86b44fc2a7a099`。`ps_init.elf` SHA-256 为 `8de447f2113c1c6c424db9ede245b23cc011bb0951ef91aa8f9e5592ec9f5424`。
- 按 `bsp/ps7_init.c` 和归档 `ps7_parameters.xml`，PS_CLK 约 33.333333 MHz，ARM PLL ×40、APU ÷2，CPU 约 666.667 MHz。DDR PLL ×48、DDR_3X ÷4，DDR3 时钟约 400 MHz（800 MT/s，16 bit）。IO PLL ×30，FCLK0 ÷5÷2、FCLK1 ÷5÷1，归档配置分别约 100 和 200 MHz。以上为配置值。GTC 为 CPU 时钟的一半，固件用 333,333,343 Hz 换算。
- xPack OpenOCD `0.12.0+dev-02228-ge5888bda3-dirty`（2025-10-04 22:44），经 FT2232H A 通道 D2XX bridge 运行 PS RAM。两次均记录 `BOOT_MODE=0x00000000`，DAP 读到 `AHB AP IDR=0x44770001`。PS 初始化回执均为 `0x5053494e 0x0 0x0 0x30800100`，依次为 magic、返回码、启动模式和版本寄存器读数。
- 两次 CPU0 都在 Supervisor 模式停到完成断点，`CPSR=0x60000193`，`PC=0x001004c4`。两次基准执行前后均为 `DFSR=0x00000801`、`IFSR=0x00000000`，其中 DFSR 是此前诊断留下的值。CPU0 的 I-cache、D-cache 控制位为 1，MMU 关闭，DDR 数据访问未使用 D-cache，L2 控制寄存器为 0。
- 原始证据为 [Run 1 OpenOCD](build/hardware-run/run-1/openocd.log) 和 [Run 1 results.bin](build/hardware-run/run-1/results.bin)，以及 [Run 2 OpenOCD](build/hardware-run/run-2/openocd.log) 和 [Run 2 results.bin](build/hardware-run/run-2/results.bin)。

从 `zynq/` 重新生成结果表

```powershell
python .\scripts\parse_results.py .\build\hardware-run\run-1\results.bin .\BENCHMARK.md --repeat .\build\hardware-run\run-2\results.bin
```

## 硬件结果

`parse_results.py` 从 JTAG 回读的结果块生成下表。framebuffer FPS 为 headless 指标。

- XRGB8888，2160×1080，每场景 12 帧。
- 结果头 `magic=0x46534342`、`version=1`、`status=1`、`scene_count=10`、`ps7_init_status=0`。
- 时间按固件使用的 GTC 频率 333333343 Hz 换算。CPU 周期约为 GTC tick 的两倍。

### Run 1 逐场景数据

| 场景 | 帧数 | 渲染均值/最小/最大/P95（GTC tick） | flush 均值（GTC tick） | framebuffer 均值/最小/最大/P95（GTC tick） | 渲染均值/最小/最大/P95（µs） | framebuffer 均值/最小/最大/P95（µs） | 渲染 FPS | headless framebuffer FPS | CRC32 | CRC 比对 | 堆字节 | 池字节 |
|---|---:|---|---:|---|---|---|---:|---:|---:|---|---:|---:|
| full_screen_fill | 12 | 52496693/52496666/52496829/52496829 | 2187079.67 | 54683773/54683741/54683960/54683960 | 157490/157490/157490/157490 | 164051/164051/164052/164052 | 6.350 | 6.096 | `0x75b92390` | PASS | 0 | 0 |
| rectangles | 12 | 85384321/84991885/85726887/85726887 | 2187075.33 | 87571397/87178960/87913962/87913962 | 256153/254976/257181/257181 | 262714/261537/263742/263742 | 3.904 | 3.806 | `0xda462236` | PASS | 0 | 0 |
| image_blit | 12 | 53987182/53987115/53987451/53987451 | 2187079.25 | 56174261/56174193/56174535/56174535 | 161962/161961/161962/161962 | 168523/168523/168524/168524 | 6.174 | 5.934 | `0xf8b886fe` | PASS | 0 | 0 |
| text | 12 | 100476835/100473088/100477281/100477281 | 2187081.00 | 102663916/102660169/102664362/102664362 | 301430/301419/301432/301432 | 307992/307980/307993/307993 | 3.318 | 3.247 | `0xf81c515f` | PASS | 0 | 0 |
| alpha_blend | 12 | 83388553/83388001/83388949/83388949 | 2187075.83 | 85575629/85575076/85576027/85576027 | 250166/250164/250167/250167 | 256727/256725/256728/256728 | 3.997 | 3.895 | `0x70543150` | PASS | 0 | 0 |
| moving_image | 12 | 54724445/54724355/54724556/54724556 | 2187079.58 | 56911524/56911434/56911640/56911640 | 164173/164173/164174/164174 | 170735/170734/170735/170735 | 6.091 | 5.857 | `0x52466c7c` | PASS | 0 | 0 |
| partial_refresh | 12 | 6841436/2429998/55366124/55366124 | 2187075.67 | 9028512/4617074/57553199/57553199 | 20524/7290/166098/166098 | 27086/13851/172660/172660 | 48.723 | 36.920 | `0xc6135cb9` | PASS | 0 | 0 |
| full_refresh | 12 | 54240428/54240335/54240556/54240556 | 2187076.75 | 56427505/56427411/56427631/56427631 | 162721/162721/162722/162722 | 169283/169282/169283/169283 | 6.145 | 5.907 | `0x043f8acf` | PASS | 0 | 0 |
| animated_multi_widget | 12 | 91672778/91025438/91915412/91915412 | 2187084.75 | 93859862/93212528/94102496/94102496 | 275018/273076/275746/275746 | 281580/279638/282307/282307 | 3.636 | 3.551 | `0xcd1a06b4` | PASS | 0 | 0 |
| scope | 12 | 56778692/56776877/56787079/56787079 | 2187076.58 | 58965769/58963952/58974167/58974167 | 170336/170331/170361/170361 | 176897/176892/176922/176922 | 5.871 | 5.653 | `0x9da9a1f1` | PASS | 0 | 0 |

### Run 2 重复性

逐场景比较用总 GTC 周期除以帧数。Δ 为 Run 2 减 Run 1，百分比以 Run 1 为基准。

| 场景 | 渲染两跑均值（GTC tick/帧） | 渲染 Δ | flush 两跑均值（GTC tick/帧） | flush Δ | framebuffer 两跑均值（GTC tick/帧） | framebuffer Δ | headless FPS Run 1 / Run 2 | Run 2 CRC32 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| full_screen_fill | 53,175,651.12 | +1,357,915.08 (+2.58667%) | 2,187,080.33 | +1.33 (+0.00006%) | 55,362,731.46 | +1,357,916.42 (+2.48322%) | 6.096 / 5.948 | `0x75b92390` PASS |
| rectangles | 86,482,653.42 | +2,196,663.33 (+2.57268%) | 2,187,075.54 | +0.42 (+0.00002%) | 88,669,728.96 | +2,196,663.75 (+2.50843%) | 3.806 / 3.713 | `0xda462236` PASS |
| image_blit | 54,683,530.79 | +1,392,696.92 (+2.57968%) | 2,187,077.92 | -2.67 (-0.00012%) | 56,870,608.71 | +1,392,694.25 (+2.47924%) | 5.934 / 5.790 | `0xf8b886fe` PASS |
| text | 101,197,884.58 | +1,442,098.50 (+1.43525%) | 2,187,078.33 | -5.33 (-0.00024%) | 103,384,962.92 | +1,442,093.17 (+1.40467%) | 3.247 / 3.202 | `0xf81c515f` PASS |
| alpha_blend | 84,456,695.00 | +2,136,282.50 (+2.56184%) | 2,187,075.92 | +0.17 (+0.00001%) | 86,643,770.92 | +2,136,282.67 (+2.49637%) | 3.895 / 3.800 | `0x70543150` PASS |
| moving_image | 55,428,977.50 | +1,409,064.83 (+2.57484%) | 2,187,077.46 | -4.25 (-0.00019%) | 57,616,054.96 | +1,409,060.58 (+2.47588%) | 5.857 / 5.716 | `0x52466c7c` PASS |
| partial_refresh | 6,929,657.88 | +176,443.08 (+2.57904%) | 2,187,075.50 | -0.33 (-0.00002%) | 9,116,733.38 | +176,442.75 (+1.95428%) | 36.920 / 36.212 | `0xc6135cb9` PASS |
| full_refresh | 54,940,412.96 | +1,399,968.25 (+2.58104%) | 2,187,076.38 | -0.75 (-0.00003%) | 57,127,489.33 | +1,399,967.50 (+2.48100%) | 5.907 / 5.764 | `0x043f8acf` PASS |
| animated_multi_widget | 92,803,830.96 | +2,262,105.92 (+2.46759%) | 2,187,080.00 | -9.50 (-0.00043%) | 94,990,910.96 | +2,262,096.42 (+2.41008%) | 3.551 / 3.468 | `0xcd1a06b4` PASS |
| scope | 57,492,949.71 | +1,428,514.42 (+2.51593%) | 2,187,076.04 | -1.08 (-0.00005%) | 59,680,025.75 | +1,428,513.33 (+2.42261%) | 5.653 / 5.519 | `0x9da9a1f1` PASS |

最大绝对差、最大相对差和最大总体方差按场景分别取最大值。总体方差只描述这两个运行均值的离散程度。

- 渲染 的最大绝对差为 2,262,105.92 tick/帧（`animated_multi_widget`），最大相对差 2.58667%（`full_screen_fill`），最大总体方差 1,279,280,794,554.59 (tick/帧)²（`animated_multi_widget`）。
- flush 的最大绝对差为 9.50 tick/帧（`animated_multi_widget`），最大相对差 0.00043%（`animated_multi_widget`），最大总体方差 22.56 (tick/帧)²（`animated_multi_widget`）。
- framebuffer 的最大绝对差为 2,262,096.42 tick/帧（`animated_multi_widget`），最大相对差 2.50843%（`rectangles`），最大总体方差 1,279,270,049,574.05 (tick/帧)²（`animated_multi_widget`）。

下表对每次运行的全部帧加权汇总。计时覆盖渲染与 flush。场景结束后的 CRC 计算、PS 初始化和 JTAG 传输在该计时范围之外。

| 运行 | 帧数 | 渲染均值（GTC tick/帧） | flush 均值（GTC tick/帧） | framebuffer 均值（ms/帧） | 渲染 FPS | headless framebuffer FPS |
|---|---:|---:|---:|---:|---:|---:|
| Run 1 | 120 | 63,999,136.75 | 2,187,078.44 | 198.559 | 5.208 | 5.036 |
| Run 2 | 120 | 65,519,312.03 | 2,187,076.24 | 203.119 | 5.088 | 4.923 |

两次合计 240 帧的 framebuffer 均值为 200.839 ms/帧。Run 2 比 Run 1 变化 +4.561 ms/帧（+2.297%）。

## C2 实验对照与状态

九组实验各完成两次连续 D2XX/OpenOCD PS RAM 运行。每次均读取到 `BOOT_MODE=0x00000000`，十个场景各运行 12 帧并获得 10/10 CRC32 PASS。`bkpt #0` 时 AHB-AP 直接回读 DDR framebuffer 的右下角像素。XRGB8888 在 `0x108E61FC` 读到 `0x00070C12`，RGB565 在 `0x104730FE` 读到 `0x0062`。`bkpt #1` 时确认 MMU、I/D cache、PL310 和 SCU 已关闭。每组目录包含两次 `openocd.log`、`results.bin`、`teardown-results.bin` 和逐场景报告。

两次共 240 帧。framebuffer 时间包含渲染和 flush，FPS 为该时间的倒数，统计到物理 DDR 写回。各组 GTC 频率相同，因此 C1 加速比的精确值为 `16,067,112,416 / 该组总 GTC tick`。下表加速比显示到小数点后六位。Run 2 差值以 Run 1 为基准。

| 实验 | 渲染 ms/帧 | flush ms/帧 | Run 1 / Run 2 framebuffer ms/帧 | 双跑均值 ms/帧 | headless FPS | 总 GTC tick | 相对 C1 | Run 2 差值 ms/帧（%） | 最大场景相对差 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| C1 基线 | 194.278 | 6.561 | 198.559 / 203.119 | 200.839 | 4.979 | 16,067,112,416 | 1.000000× | +4.560519（+2.296812%） | `rectangles` 2.508426% |
| C2-1a | 22.149 | 6.567 | 28.649 / 28.785 | 28.717 | 34.823 | 2,297,351,181 | 6.993755× | +0.136602（+0.476820%） | `animated_multi_widget` 1.810113% |
| C2-1b | 13.196 | 12.714 | 25.903 / 25.916 | 25.909 | 38.596 | 2,072,749,606 | 7.751594× | +0.013226（+0.051060%） | `full_screen_fill` 0.082037% |
| C2-2 | 13.360 | 6.796 | 20.161 / 20.150 | 20.156 | 49.613 | 1,612,466,219 | 9.964309× | −0.011308（−0.056086%） | `text` 0.228220% |
| C2-3 XRGB8888 | 13.194 | 11.748 | 24.942 / 24.942 | 24.942 | 40.093 | 1,995,361,806 | 8.052230× | +0.000467（+0.001874%） | `partial_refresh` 0.080744% |
| C2-3 RGB565 | 13.358 | 6.329 | 19.679 / 19.694 | 19.687 | 50.796 | 1,574,937,512 | 10.201746× | +0.014939（+0.075915%） | `partial_refresh` 0.237319% |
| C2-4 `-O3` | 9.375 | 11.737 | 21.111 / 21.113 | 21.112 | 47.366 | 1,688,961,456 | 9.513013× | +0.001088（+0.005153%） | `scope` 0.095649% |
| C2-4 `-Os` | 20.845 | 11.756 | 32.600 / 32.602 | 32.601 | 30.674 | 2,608,065,908 | 6.160547× | +0.002613（+0.008015%） | `partial_refresh` 0.027215% |
| C2-5 XRGB8888 | 8.649 | 11.743 | 20.382 / 20.401 | 20.391 | 49.040 | 1,631,310,771 | 9.849204× | +0.019658（+0.096448%） | `partial_refresh` 0.624506% |
| C2-5 RGB565 | 5.275 | 6.326 | 11.601 / 11.601 | 11.601 | 86.200 | 928,072,207 | 17.312352× | −0.000352（−0.003035%） | `partial_refresh` 0.142765% |

| 实验 | 缓存 | 像素格式 | 编译 | flush | NEON | `.text` 字节 | `benchmark.elf` SHA-256 | 两次 CRC |
|---|---|---|---|---|---|---:|---|---|
| C1 基线 | Legacy | XRGB8888 | `-O2` | 全帧 | 关闭 | 未记录 | `cdb24b0441704b26588c69f8c6534c09ad6a65e0dee0f8684c86b44fc2a7a099` | 10/10 + 10/10 |
| [C2-1a](build/c2/c2_1a_mmu_l1_xrgb8888_o2/hardware-results.md) | MMU-L1 | XRGB8888 | `-O2` | 全帧 | 关闭 | 13,452 | `88a011d71cab3eea68eb04c7e2342d36156be9cf0fe9df52939b9d3e7d60e086` | 10/10 + 10/10 |
| [C2-1b](build/c2/c2_1b_mmu_l1_l2_xrgb8888_o2/hardware-results.md) | MMU-L1-L2 | XRGB8888 | `-O2` | 全帧 | 关闭 | 13,932 | `e7d1b5f28d7752b7bf4a856e0806548add0af57a9655ab4cff30fefefa0b1419` | 10/10 + 10/10 |
| [C2-2](build/c2/c2_2_rgb565_o2/hardware-results.md) | MMU-L1-L2 | RGB565 | `-O2` | 全帧 | 关闭 | 13,924 | `fcfd2bad122185d11fb49fa30dd942820fa705781c0a07d19bdce1e3da480596` | 10/10 + 10/10 |
| [C2-3 XRGB8888](build/c2/c2_3_dirty_xrgb8888_o2/hardware-results.md) | MMU-L1-L2 | XRGB8888 | `-O2` | dirty | 关闭 | 14,444 | `edc3be6d006f82504d7c100e6a74a974ab800d765b66394af6e351b6504bec79` | 10/10 + 10/10 |
| [C2-3 RGB565](build/c2/c2_3_dirty_rgb565_o2/hardware-results.md) | MMU-L1-L2 | RGB565 | `-O2` | dirty | 关闭 | 14,436 | `c590c28c6690eb6ec5be8d7d84b6a81eb43a0776a30455c1c72bf9dc71ddee07` | 10/10 + 10/10 |
| [C2-4 `-O3`](build/c2/c2_4_xrgb8888_o3/hardware-results.md) | MMU-L1-L2 | XRGB8888 | `-O3` | dirty | 关闭 | 19,728 | `3b4923dc6725acff6fdf3f2810e207b6fbcede30428f57e7d84c7b46663e2429` | 10/10 + 10/10 |
| [C2-4 `-Os`](build/c2/c2_4_xrgb8888_os/hardware-results.md) | MMU-L1-L2 | XRGB8888 | `-Os` | dirty | 关闭 | 13,096 | `7c53351758d7fd2fbce42420777ecf11463abc409d2d014282f631f0734a5474` | 10/10 + 10/10 |
| [C2-5 XRGB8888](build/c2/c2_5_neon_xrgb8888/hardware-results.md) | MMU-L1-L2 | XRGB8888 | `-O3` | dirty | 开启 | 24,464 | `193a53283016ec7b48ac9e264f826eed52b1af7d9c98e7425e296166426fc362` | 10/10 + 10/10 |
| [C2-5 RGB565](build/c2/c2_5_neon_rgb565/hardware-results.md) | MMU-L1-L2 | RGB565 | `-O3` | dirty | 开启 | 24,456 | `827f6e6b1df92708ebd0304585d9ab89ef5f9f8414991a48c9f0f077c6ea3f97` | 10/10 + 10/10 |

| 实验 | `full_screen_fill` 有效写入 MB/s | `scope` headless FPS | `partial_refresh` headless FPS |
|---|---:|---:|---:|
| C1 基线 | 58.493 | 5.585 | 36.563 |
| C2-1a | 533.347 | 37.076 | 110.249 |
| C2-1b | 886.816 | 38.353 | 71.442 |
| C2-2 | 443.544 | 50.032 | 127.381 |
| C2-3 XRGB8888 | 886.815 | 38.336 | 234.284 |
| C2-3 RGB565 | 443.544 | 50.025 | 317.299 |
| C2-4 `-O3` | 1328.358 | 46.376 | 268.169 |
| C2-4 `-Os` | 532.630 | 29.909 | 193.161 |
| C2-5 XRGB8888 | 1543.810 | 46.521 | 270.367 |
| C2-5 RGB565 | 1564.052 | 81.201 | 462.240 |

`full_screen_fill` 的有效写入 MB/s 按 framebuffer 字节数与渲染时间计算，单位为十进制 MB。每组 `.text` 和 SHA-256 取自已回读验证的 ELF 构建清单，C1 的 ELF 哈希取自原始运行记录。九组共用的 `ps_init.elf` SHA-256 为 `9ddab0d0b74462233493a86fc1cc8f8ff65dedc5402fcd2d72019aa089f1451f`。无参数构建的 `benchmark.elf` 与 C2-5 XRGB8888 归档哈希相同。`host_ref` 的 20 个 CRC 与 C1 确认的两种格式参考值逐一匹配。[默认构建清单](build/arm/build-manifest.json)

修复前的 C2-1a 在完成断点前超时。修复后的第一次冒烟到达结果断点，但 AHB-AP 直接读取 PL310 时触发 DAP sticky error。正式运行由 CPU0 在断点前把 PL310/SCU 寄存器值写入 OCM，再通过 AHB-AP 回读。物理 DDR 像素仍由 AHB-AP 直接读取。这些排查运行未计入上表。[修复前日志](build/c2/c2_1a_first_attempt/run-1/openocd.log) · [冒烟日志](build/c2/c2_1a_mmu_l1_xrgb8888_o2/smoke-retry/run-1/openocd.log)

## C3 LVGL 实板结果

六组 C3 实验均使用 LVGL 9.3、2160 × 1080 framebuffer、Cortex-A9 -O3/NEON、MMU-L1-L2 和 GTC 333,333,343 Hz。每组执行两次连续的易失性 PS RAM 实板运行。每次运行均记录 BOOT_MODE 0xF800025C 低四位为 0、Host LVGL CRC 3/3 PASS、AHB-AP DDR 像素样本相符和 Breakpoint 1/2 与 teardown 检查通过。

两种像素格式的已知非黑色像素在 12 次运行中均通过 AHB-AP 物理 DDR 回读。XRGB8888 位于 0x10889370，值为 0xff174d40。RGB565 位于 0x104449b8，值为 0x1268。Breakpoint 1 时 FreeRTOS GIC distributor、CPU interface、Private Timer 和 Global Timer 控制值均为 0。Breakpoint 2 快照确认 MMU、L1、PL310 和 SCU 均已关闭。

两个 partial draw buffer 在三种执行模式下均为 2160 × 64 像素。XRGB8888 每个 buffer 552,960 B，合计 1,105,920 B。RGB565 每个 buffer 276,480 B，合计 552,960 B。阶段计时包括数据更新、LVGL render、dirty buffer 复制和 DDR cache clean，CRC 计算在帧计时区间外。headless framebuffer FPS 只按写回 DDR 时间换算。

| 实验归档 | 执行模式 | 像素格式 | .text / .bss B | LVGL 峰值 / 最大碎片 | live / menu 总帧均值 µs | 阶段 CRC32，两次均 3/3 PASS | benchmark.elf SHA-256 |
|---|---|---|---:|---:|---:|---|---|
| [C3-1a](build/c3/c3_1a_bm_lvgl_xrgb8888/hardware-results.md) | 裸机 | XRGB8888 | 539,392 / 5,882,364 | 22,928 B / 1% | 46,458 / 57,930 | a34863c4 / 1f06a870 / 4a4b696d | b5e132d3f70df0e687f60b318b7ac24f3b91157771c37fb1958dd83f19a6eed6 |
| [C3-2a](build/c3/c3_2a_rtos_single_xrgb8888/hardware-results.md) | FreeRTOS 单任务 | XRGB8888 | 548,468 / 6,413,508 | 22,928 B / 1% | 46,641.5 / 58,147.5 | a34863c4 / 1f06a870 / 4a4b696d | 4b2d6efc5129f7d1b9aba7c38de1670e9c5467c4becde92f47376b968349e600 |
| [C3-3a](build/c3/c3_3a_rtos_acq_xrgb8888/hardware-results.md) | FreeRTOS + 采集 | XRGB8888 | 548,836 / 6,413,508 | 22,928 B / 1% | 49,070 / 61,232.5 | a34863c4 / 1f06a870 / 4a4b696d | e830a17b031ff4c39f2fb7bf3ab374f9c2bfcc8d59a8f32bdc349ba74ee68260 |
| [C3-1b](build/c3/c3_1b_bm_lvgl_rgb565/hardware-results.md) | 裸机 | RGB565 | 539,392 / 5,325,308 | 22,928 B / 1% | 42,568.5 / 50,892.5 | f6a9eccf / ba3507f6 / 9ce27805 | 8fad38faf87d57c50727b0a30bceec7a91ff831b4b9f33da88336ce8f785ba3d |
| [C3-2b](build/c3/c3_2b_rtos_single_rgb565/hardware-results.md) | FreeRTOS 单任务 | RGB565 | 548,468 / 5,856,452 | 22,928 B / 1% | 42,684.5 / 51,037.5 | f6a9eccf / ba3507f6 / 9ce27805 | eec3bda5eb638f0a0b489f5fa89bb3c3e360c848c0dd063031eaa63f174e9256 |
| [C3-3b](build/c3/c3_3b_rtos_acq_rgb565/hardware-results.md) | FreeRTOS + 采集 | RGB565 | 548,836 / 5,856,452 | 22,928 B / 1% | 44,905 / 53,712 | f6a9eccf / ba3507f6 / 9ce27805 | 97aca8bf85073ab3b1c72fa4923e31f4a5bfd715f86eadae391fdaf5a37ca8c7 |

下表的 update、render、copy 和 clean 列为两次运行平均帧均值的再平均。P95、最大时间、最大减最小抖动和 headless FPS 列保留每次实板数据。idle_clock 只有 1 帧清理，其余 11 帧是 LVGL 零 flush。

| 模式 | 格式 | 阶段 | update µs | render µs | copy µs | clean µs | 总帧均值 µs | P95 Run 1 / 2 µs | 最大 Run 1 / 2 µs | max-min 抖动 Run 1 / 2 µs | headless FPS Run 1 / 2 | 60 / 30 FPS 预算内比例 |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 裸机 | XRGB8888 | live_waveform | 5,054.5 | 18,574 | 14,813 | 8,015.5 | 46,458 | 47,022 / 46,885 | 47,022 / 46,885 | 887 / 913 | 21.485 / 21.564 | 0% / 0% |
| 裸机 | XRGB8888 | menu_interact | 5,181 | 27,209 | 16,298.5 | 9,240.5 | 57,930 | 73,807 / 73,615 | 73,807 / 73,615 | 18,116 / 18,244 | 17.242 / 17.282 | 0% / 0% |
| 裸机 | XRGB8888 | idle_clock | 2.5 | 28 | 2 | 3 | 37 | 428 / 429 | 428 / 429 | 428 / 429 | 27210.884 / 27210.884 | 100% / 100% |
| FreeRTOS 单任务 | XRGB8888 | live_waveform | 5,068 | 18,719 | 14,846.5 | 8,005 | 46,641.5 | 47,189 / 47,039 | 47,189 / 47,039 | 989 / 830 | 21.422 / 21.459 | 0% / 0% |
| FreeRTOS 单任务 | XRGB8888 | menu_interact | 5,185.5 | 27,378.5 | 16,344.5 | 9,235 | 58,147.5 | 73,938 / 73,858 | 73,938 / 73,858 | 18,239 / 18,114 | 17.200 / 17.196 | 0% / 0% |
| FreeRTOS 单任务 | XRGB8888 | idle_clock | 3 | 28 | 2 | 3 | 37.5 | 430 / 425 | 430 / 425 | 429 / 424 | 26607.539 / 26905.830 | 100% / 100% |
| FreeRTOS + 采集 | XRGB8888 | live_waveform | 5,315 | 19,740 | 15,618.5 | 8,394.5 | 49,070 | 49,538 / 49,561 | 49,538 / 49,561 | 815 / 972 | 20.366 / 20.393 | 0% / 0% |
| FreeRTOS + 采集 | XRGB8888 | menu_interact | 5,435.5 | 28,871 | 17,248 | 9,675.5 | 61,232.5 | 77,866 / 77,777 | 77,866 / 77,777 | 19,293 / 19,187 | 16.323 / 16.339 | 0% / 0% |
| FreeRTOS + 采集 | XRGB8888 | idle_clock | 3 | 28 | 2.5 | 3 | 37.5 | 432 / 429 | 432 / 429 | 431 / 428 | 26666.667 / 26785.714 | 100% / 100% |
| 裸机 | RGB565 | live_waveform | 5,074 | 25,813 | 6,757 | 4,923.5 | 42,568.5 | 42,611 / 42,603 | 42,611 / 42,603 | 87 / 45 | 23.496 / 23.487 | 0% / 0% |
| 裸机 | RGB565 | menu_interact | 5,213.5 | 32,939 | 7,112 | 5,627 | 50,892.5 | 59,694 / 59,718 | 59,694 / 59,718 | 10,077 / 10,074 | 19.649 / 19.650 | 0% / 0% |
| 裸机 | RGB565 | idle_clock | 2 | 27 | 2 | 2 | 33.5 | 387 / 391 | 387 / 391 | 387 / 391 | 30000.000 / 29702.970 | 100% / 100% |
| FreeRTOS 单任务 | RGB565 | live_waveform | 5,086 | 25,915 | 6,766.5 | 4,913.5 | 42,684.5 | 42,737 / 42,697 | 42,737 / 42,697 | 45 / 73 | 23.412 / 23.443 | 0% / 0% |
| FreeRTOS 单任务 | RGB565 | menu_interact | 5,210.5 | 33,078.5 | 7,125.5 | 5,618.5 | 51,037.5 | 59,852 / 59,755 | 59,852 / 59,755 | 10,054 / 10,046 | 19.580 / 19.607 | 0% / 0% |
| FreeRTOS 单任务 | RGB565 | idle_clock | 2 | 27 | 1.5 | 2 | 34 | 383 / 390 | 383 / 390 | 382 / 389 | 29776.675 / 29268.293 | 100% / 100% |
| FreeRTOS + 采集 | RGB565 | live_waveform | 5,328.5 | 27,267.5 | 7,143 | 5,163.5 | 44,905 | 44,939 / 44,935 | 44,939 / 44,935 | 70 / 88 | 22.269 / 22.269 | 0% / 0% |
| FreeRTOS + 采集 | RGB565 | menu_interact | 5,461.5 | 34,823 | 7,539.5 | 5,885.5 | 53,712 | 62,924 / 62,981 | 62,924 / 62,981 | 10,537 / 10,620 | 18.621 / 18.615 | 0% / 0% |
| FreeRTOS + 采集 | RGB565 | idle_clock | 2.5 | 27 | 1.5 | 2 | 34 | 391 / 386 | 391 / 386 | 390 / 385 | 29126.214 / 29629.630 | 100% / 100% |

以下 dirty 像素和 cache line 为各 12 帧阶段累计值，斜杠后为每帧均值。一个 flush callback 对已复制的整个 dirty rectangle 行集合统一 clean，每个 callback 执行一次 Cache Sync。

| 格式 | 阶段 | flush 次数 / 每帧 | dirty pixels / 每帧 | cache lines / 每帧 | 零 flush 帧 |
|---|---|---:|---:|---:|---:|
| XRGB8888 | live_waveform | 84 / 7 | 11,059,200 / 921,600 | 1,390,080 / 115,840 | 0 |
| XRGB8888 | menu_interact | 131 / 10.917 | 12,406,060 / 1,033,838.3 | 1,559,668 / 129,972.333 | 0 |
| XRGB8888 | idle_clock | 1 / 0.083 | 2,880 / 240 | 384 / 32 | 11 |
| RGB565 | live_waveform | 84 / 7 | 11,059,200 / 921,600 | 698,880 / 58,240 | 0 |
| RGB565 | menu_interact | 131 / 10.917 | 12,406,060 / 1,033,838.3 | 784,252 / 65,354.333 | 0 |
| RGB565 | idle_clock | 1 / 0.083 | 2,880 / 240 | 224 / 18.667 | 11 |

下表保留 FreeRTOS 两次运行的 tick ISR、任务通知、上下文切换、任务栈和 heap 数据。

| 格式 | 模式 | 指标 | 复跑 1 | 复跑 2 |
|---|---|---|---:|---:|
| XRGB8888 | FreeRTOS 单任务 | Tick ISR 次数 | 3085 | 3084 |
| XRGB8888 | FreeRTOS 单任务 | Tick ISR 均值/最大周期 | 303 / 1294 GTC tick | 302 / 1264 GTC tick |
| XRGB8888 | FreeRTOS 单任务 | Tick ISR 均值/最大耗时 | 0.909 / 3.882 µs | 0.906 / 3.792 µs |
| XRGB8888 | FreeRTOS 单任务 | 任务通知次数 | 0 | 0 |
| XRGB8888 | FreeRTOS 单任务 | 任务通知均值/最大周期 | 0 / 0 GTC tick | 0 / 0 GTC tick |
| XRGB8888 | FreeRTOS 单任务 | 任务通知均值/最大延迟 | 0.000 / 0.000 µs | 0.000 / 0.000 µs |
| XRGB8888 | FreeRTOS 单任务 | 上下文切换次数 | 36 | 36 |
| XRGB8888 | FreeRTOS 单任务 | 上下文切换均值/最大周期 | 278 / 480 GTC tick | 277 / 589 GTC tick |
| XRGB8888 | FreeRTOS 单任务 | 上下文切换均值/最大耗时 | 0.834 / 1.440 µs | 0.831 / 1.767 µs |
| XRGB8888 | FreeRTOS 单任务 | 渲染任务栈剩余/已用 | 59260 / 6276 B | 59260 / 6276 B |
| XRGB8888 | FreeRTOS 单任务 | 采集任务栈剩余/已用 | 0 / 0 B | 0 / 0 B |
| XRGB8888 | FreeRTOS 单任务 | FreeRTOS heap 总量/峰值占用 | 524288 / 65648 B | 524288 / 65648 B |
| XRGB8888 | FreeRTOS + 采集 | Tick ISR 次数 | 3247 | 3245 |
| XRGB8888 | FreeRTOS + 采集 | Tick ISR 均值/最大周期 | 390 / 1394 GTC tick | 392 / 1482 GTC tick |
| XRGB8888 | FreeRTOS + 采集 | Tick ISR 均值/最大耗时 | 1.170 / 4.182 µs | 1.176 / 4.446 µs |
| XRGB8888 | FreeRTOS + 采集 | 任务通知次数 | 36 | 36 |
| XRGB8888 | FreeRTOS + 采集 | 任务通知均值/最大周期 | 100778 / 314631 GTC tick | 122422 / 313052 GTC tick |
| XRGB8888 | FreeRTOS + 采集 | 任务通知均值/最大延迟 | 302.334 / 943.893 µs | 367.266 / 939.156 µs |
| XRGB8888 | FreeRTOS + 采集 | 上下文切换次数 | 6543 | 6539 |
| XRGB8888 | FreeRTOS + 采集 | 上下文切换均值/最大周期 | 90 / 638 GTC tick | 89 / 678 GTC tick |
| XRGB8888 | FreeRTOS + 采集 | 上下文切换均值/最大耗时 | 0.270 / 1.914 µs | 0.267 / 2.034 µs |
| XRGB8888 | FreeRTOS + 采集 | 渲染任务栈剩余/已用 | 59260 / 6276 B | 58900 / 6636 B |
| XRGB8888 | FreeRTOS + 采集 | 采集任务栈剩余/已用 | 7740 / 452 B | 7740 / 452 B |
| XRGB8888 | FreeRTOS + 采集 | FreeRTOS heap 总量/峰值占用 | 524288 / 73944 B | 524288 / 73944 B |
| RGB565 | FreeRTOS 单任务 | Tick ISR 次数 | 2046 | 2044 |
| RGB565 | FreeRTOS 单任务 | Tick ISR 均值/最大周期 | 310 / 1161 GTC tick | 313 / 1297 GTC tick |
| RGB565 | FreeRTOS 单任务 | Tick ISR 均值/最大耗时 | 0.930 / 3.483 µs | 0.939 / 3.891 µs |
| RGB565 | FreeRTOS 单任务 | 任务通知次数 | 0 | 0 |
| RGB565 | FreeRTOS 单任务 | 任务通知均值/最大周期 | 0 / 0 GTC tick | 0 / 0 GTC tick |
| RGB565 | FreeRTOS 单任务 | 任务通知均值/最大延迟 | 0.000 / 0.000 µs | 0.000 / 0.000 µs |
| RGB565 | FreeRTOS 单任务 | 上下文切换次数 | 36 | 36 |
| RGB565 | FreeRTOS 单任务 | 上下文切换均值/最大周期 | 267 / 514 GTC tick | 290 / 503 GTC tick |
| RGB565 | FreeRTOS 单任务 | 上下文切换均值/最大耗时 | 0.801 / 1.542 µs | 0.870 / 1.509 µs |
| RGB565 | FreeRTOS 单任务 | 渲染任务栈剩余/已用 | 59252 / 6284 B | 59252 / 6284 B |
| RGB565 | FreeRTOS 单任务 | 采集任务栈剩余/已用 | 0 / 0 B | 0 / 0 B |
| RGB565 | FreeRTOS 单任务 | FreeRTOS heap 总量/峰值占用 | 524288 / 65648 B | 524288 / 65648 B |
| RGB565 | FreeRTOS + 采集 | Tick ISR 次数 | 2158 | 2158 |
| RGB565 | FreeRTOS + 采集 | Tick ISR 均值/最大周期 | 410 / 1390 GTC tick | 411 / 1298 GTC tick |
| RGB565 | FreeRTOS + 采集 | Tick ISR 均值/最大耗时 | 1.230 / 4.170 µs | 1.233 / 3.894 µs |
| RGB565 | FreeRTOS + 采集 | 任务通知次数 | 36 | 36 |
| RGB565 | FreeRTOS + 采集 | 任务通知均值/最大周期 | 104297 / 314673 GTC tick | 112866 / 294696 GTC tick |
| RGB565 | FreeRTOS + 采集 | 任务通知均值/最大延迟 | 312.891 / 944.019 µs | 338.598 / 884.088 µs |
| RGB565 | FreeRTOS + 采集 | 上下文切换次数 | 4365 | 4365 |
| RGB565 | FreeRTOS + 采集 | 上下文切换均值/最大周期 | 92 / 653 GTC tick | 93 / 703 GTC tick |
| RGB565 | FreeRTOS + 采集 | 上下文切换均值/最大耗时 | 0.276 / 1.959 µs | 0.279 / 2.109 µs |
| RGB565 | FreeRTOS + 采集 | 渲染任务栈剩余/已用 | 59252 / 6284 B | 59252 / 6284 B |
| RGB565 | FreeRTOS + 采集 | 采集任务栈剩余/已用 | 7740 / 452 B | 7740 / 452 B |
| RGB565 | FreeRTOS + 采集 | FreeRTOS heap 总量/峰值占用 | 524288 / 73944 B | 524288 / 73944 B |

每组 LVGL lv_mem_monitor_t 峰值均为 22,928 B，各阶段最大碎片率为 1%。FreeRTOS 单任务 heap_4 峰值为 65,648 B，增加采集任务后为 73,944 B。

| 模式 | 格式 | 阶段 | Run 1 总帧均值 µs | Run 2 总帧均值 µs | Run 2 - Run 1 µs | 变化 |
|---|---|---|---:|---:|---:|---:|
| 裸机 | XRGB8888 | live_waveform | 46,543 | 46,373 | -170 | -0.365% |
| 裸机 | XRGB8888 | menu_interact | 57,997 | 57,863 | -134 | -0.231% |
| 裸机 | XRGB8888 | idle_clock | 37 | 37 | +0 | +0.000% |
| FreeRTOS 单任务 | XRGB8888 | live_waveform | 46,682 | 46,601 | -81 | -0.174% |
| FreeRTOS 单任务 | XRGB8888 | menu_interact | 58,141 | 58,154 | +13 | +0.022% |
| FreeRTOS 单任务 | XRGB8888 | idle_clock | 38 | 37 | -1 | -2.632% |
| FreeRTOS + 采集 | XRGB8888 | live_waveform | 49,102 | 49,038 | -64 | -0.130% |
| FreeRTOS + 采集 | XRGB8888 | menu_interact | 61,263 | 61,202 | -61 | -0.100% |
| FreeRTOS + 采集 | XRGB8888 | idle_clock | 38 | 37 | -1 | -2.632% |
| 裸机 | RGB565 | live_waveform | 42,560 | 42,577 | +17 | +0.040% |
| 裸机 | RGB565 | menu_interact | 50,894 | 50,891 | -3 | -0.006% |
| 裸机 | RGB565 | idle_clock | 33 | 34 | +1 | +3.030% |
| FreeRTOS 单任务 | RGB565 | live_waveform | 42,712 | 42,657 | -55 | -0.129% |
| FreeRTOS 单任务 | RGB565 | menu_interact | 51,073 | 51,002 | -71 | -0.139% |
| FreeRTOS 单任务 | RGB565 | idle_clock | 34 | 34 | +0 | +0.000% |
| FreeRTOS + 采集 | RGB565 | live_waveform | 44,905 | 44,905 | +0 | +0.000% |
| FreeRTOS + 采集 | RGB565 | menu_interact | 53,703 | 53,721 | +18 | +0.034% |
| FreeRTOS + 采集 | RGB565 | idle_clock | 34 | 34 | +0 | +0.000% |

三种模式的 live 与 menu active 帧均有 0% 达到 16.67 ms 的 60 FPS 预算，也有 0% 达到 33.33 ms 的 30 FPS 预算。idle_clock 阶段唯一的时钟标签更新帧在两项预算内，其他 11 帧没有 dirty area。完整逐帧结果、原始 OCM 回读、teardown 快照和 OpenOCD 日志位于上方六个实验归档。

# C4c real ScopeModel workload on Zynq-7020

All five C4c variants built for ARM. The ten volatile PS DDR runs recorded `BOOT_MODE=0x00000000`, reached both breakpoints and matched all 30 Host phase CRC32 values. Every Host and board phase reported zero steady-state allocations.

| Live waveform variant | Run 1 mean / p95 ms | Run 2 mean / p95 ms | Headless DDR FPS 1 / 2 | ≤16.67 ms 1 / 2 | ≤33.33 ms 1 / 2 | Phase CRCs 1 / 2 |
|---|---:|---:|---:|---:|---:|---:|
| [C4-0 partial quad](build/c4/c4_0_scope_partial_quad/verified/hardware-results.md) | 125.596 / 125.835 | 125.595 / 125.797 | 7.96 / 7.96 | 0% / 0% | 0% / 0% | 3/3 / 3/3 |
| [C4-1 direct quad](build/c4/c4_1_scope_direct_quad/verified/hardware-results.md) | 50.458 / 50.591 | 50.507 / 50.636 | 19.82 / 19.80 | 0% / 0% | 0% / 0% | 3/3 / 3/3 |
| [C4-2 fast-path quad](build/c4/c4_2_scope_fastpath_quad_1gsps/verified/hardware-results.md) | 9.081 / 9.109 | 9.081 / 9.120 | 110.12 / 110.12 | 100% / 100% | 100% / 100% | 3/3 / 3/3 |
| [C4-3 fast-path single](build/c4/c4_3_scope_fastpath_single_1gsps/verified/hardware-results.md) | 4.397 / 4.435 | 4.392 / 4.438 | 227.43 / 227.69 | 100% / 100% | 100% / 100% | 3/3 / 3/3 |
| [C4-4 fast-path live ADC quad](build/c4/c4_4_scope_fastpath_live_adc_quad/verified/hardware-results.md) | 9.098 / 9.291 | 9.094 / 9.279 | 109.91 / 109.96 | 100% / 100% | 100% / 100% | 3/3 / 3/3 |

C4-2, C4-3 and C4-4 recorded zero live LVGL flushes, zero live background copies and 12 waveform updates per run. Menu means for those variants ranged from 25.206 to 32.398 ms, with seven of 12 frames meeting both frame budgets in each run. Across all variants, idle averaged 44–49 µs with one 10,920-pixel clock flush and zero waveform updates. C4-4 reported separately timed ADC simulation means of 63.206 and 63.339 ms per live capture. Its headless DDR FPS uses the render-loop frame time.

All Breakpoint 1 snapshots recorded SCTLR `0x08c5187d`, SCU `0x3` and L2 `0x1`. At Breakpoint 2, SCTLR `0x08c50078` confirmed that MMU, L1 and branch prediction were disabled. L2 read `0x0` and the SCU enable bit cleared. The raw SCU register remained `0x2`, so the requested exact-zero readback was unmet.

Native AHB-AP streamed the 404,788-byte C4-2 RLE dump, including its 16-byte header, in 5.125 s. It decoded to 4,665,600 bytes and matched the Host framebuffer byte for byte at CRC32 `0x59f83c39`. The PNG files also matched byte for byte. [Hardware PNG](build/c4/c4_2_hw_framebuffer.png) · [Host PNG](build/c4/c4_2_host_ref.png) · [RLE verification](build/c4/c4_2_scope_fastpath_quad_1gsps/verified/run-1/framebuffer-verification.txt)

Regression checks passed for the simulator strict model and render builds, both test binaries, core purity with zero violations, `ninja -C simulator/build-pc2`, and the baseline `build.ps1` with 20 Host CRC rows. The strict Host model reported 63,224 bytes and the C4-2 ARM model reported 55,064 bytes.
