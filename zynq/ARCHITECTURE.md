# 裸机图形基准架构

```text
app/main.c
    -> app/scene_engine.c       共享场景和像素格式
    -> lvgl_port/               LVGL 9.3 裸机显示/时钟适配接口
    -> framebuffer abstraction  stride、像素格式、DDR 地址
    -> DDR framebuffer           0x10000000，4 KiB 对齐，headless
    -> headless backend          JTAG 结果区只保存统计和 CRC
    -> future display backend    LT9211C -> MIPI DSI，当前不实现寄存器访问
```

`host_ref` 与 ARM 目标共用 `app/scene_engine.c`、Barlow 位图和 CRC32 实现。这样主机只负责生成每个场景的预期 CRC，目标在每个场景结束后将 CRC 和 pass/fail 写入固定结果结构。场景不调用日志、网络或动态分配。

## 帧缓冲和 LVGL

- 默认格式为 XRGB8888，stride 为 `2160*4`，framebuffer 起始地址为 `0x10000000`。
- `RGB565` 通过构建参数启用，stride 为 `2160*2`，用于比较一半的像素写入量。
- `lvgl_port/lvgl_port.c` 按 LVGL 9.3 API 设置 partial draw buffer，flush 回调按行复制到 DDR 并调用 `freescope_cache_clean_range`。当前 benchmark 的 headless 场景直接调用共享 rasterizer，避免把 LVGL 调度开销混入场景绘制计时。
- `lvgl_port/lv_conf_baremetal.h` 关闭 OS、日志、SDL，使用内置固定内存池，启用软件绘制、XRGB8888 和 RGB565。

## 时间和结果

每帧先读取 Cortex-A9 Global Timer，绘制完成后清理 framebuffer，再读取结束时间。结果同时保存渲染周期、缓存清理周期、均值/最小值/最大值/P95 微秒、渲染 FPS、framebuffer FPS、CRC32、固定池大小和堆使用量。framebuffer FPS 的终点是缓存清理返回，不能当作物理显示刷新率。

结果结构放在 OCM `0x00020000`，长度不超过 `0x1000`。代码和向量从 DDR `0x00100000` 开始，栈顶为 DDR `0x00200000`。栈最初放在 OCM `0x0003f000`，2026-11-30 首次硬件运行在 `0x0003efdc` 触发数据中止，说明低地址 OCM 别名只覆盖 192 KB；栈因此移到已由 `ps_init.elf` 初始化的 DDR。`ps_init.elf` 是独立的 OCM 初始化镜像，只调用归档的 `ps7_init()`，不包含 PL 下载动作。

## 场景

共享场景包括全屏填充、矩形、图像 blit、Barlow 文本、alpha blend、移动图像、partial refresh、full refresh、多 widget 动画和等效 scope 波形加网格。当前 scope 场景是等效绘制，因为 simulator 的 C++ view 不是可直接链接的 C 库。

## MMU 与缓存

`FREESCOPE_CACHE_MODE` 提供三种构建配置。`Legacy` 保持 MMU 关闭，L1 I/D cache 控制位开启，但 DDR 仍按 Strongly-Ordered 访问，与 C1 的有效缓存状态一致。`MMU-L1` 启用 MMU 和 L1，PL310 关闭。`MMU-L1-L2` 启用 MMU、L1 和 PL310。

`startup.S` 在 benchmark 清零 `.bss` 前调用 `freescope_cache_disable()`。启动缓存时仅对先前启用的 L1 D-cache 执行 clean+invalidate，否则只执行 invalidate。MMU 初始化先失效 SCU tags、TLB、指令缓存、分支预测器和 L1 D-cache，再构建 16 KiB 对齐的 4096 项 1 MiB 恒等映射表。

| 地址范围 | Section 描述符低位 | 内存属性 |
|---|---:|---|
| `0x00000000..0x000FFFFF` | `0x11C12` | Normal Non-Cacheable，供低 OCM 结果回读 |
| `0x00100000..0x1FFFFFFF` | `0x15DE6` | Shareable Normal WB-WA，内外层可缓存，domain 15 |
| `0xE0000000..0xE02FFFFF`、`0xE1000000..0xE3FFFFFF`、`0xF8000000..0xF8FFFFFF` | `0x00C06` | Shareable Device |
| `0xFFF00000..0xFFFFFFFF` | `0x04C0E` | Xilinx 高 OCM 属性 |
| 其余地址 | `0x00000` | Translation fault |

页表写入 DDR 后执行 `DSB` 并启用 SCU。随后设置 `TTBCR=0`、`TTBR0=section_table | 0x5B`、`DACR=0xFFFFFFFF`，经 `DSB/ISB` 在 SCTLR 启用 MMU、I-cache、D-cache 和分支预测，并在 ACTLR 启用 SMP 与 cache/TLB 广播。

PL310 位于 `0xF8F02000`。L2 关闭时将 Aux Control 与 `0x72360000` 按位或，设置 Tag RAM 为 `0x111`、Data RAM 为 `0x121`，失效 `0xFFFF` ways，轮询 way 操作和 Cache Sync 完成后清除原始中断。按 CR 697094 解锁 SLCR，将 `SLCR_L2C_RAM` 设置为 `0x00020202` 并重新锁定，再启用 PL310，执行 Cache Sync，设置 ACTLR 的 D-side prefetch 和 L2 prefetch hint。范围清理先对 L1 执行 `DCCMVAC` 和 `DSB`，再逐 32 B 写入 PL310 Clean by PA `0xF8F027B0`，最后执行 Cache Sync 和 `DSB`。

`FREESCOPE_DIRTY_FLUSH` 为 `partial_refresh` 的首帧保留全屏 clean。后续帧按旧位置与新位置生成矩形，并按行扩展为 32 B 对齐的 L1/L2 clean ranges。其他场景仍清理全屏。`FREESCOPE_VERIFY_DDR` 在每个场景完成后失效 framebuffer 对应的 L1/L2 cache lines，再从 DDR 重新读取并计算 CRC。硬件脚本还会通过 AHB-AP 读取 scope framebuffer 角落像素。

`FREESCOPE_USE_NEON` 打开 fill、逐行 blit 和 alpha blend 向量内核。向量宽度后的像素或字节由标量尾部处理，alpha 通道沿用 `/255` 的整数舍入规则。关闭选项时，绘制沿用原标量路径。

结果写入并清理至物理内存后，`bkpt #0` 保留启用状态，OpenOCD 回读 CP15、OCM 结果和物理 DDR 样本。PL310 与 SCU 由 CPU0 读取寄存器并将快照写入结果区，因为 AHB-AP 在 MMU 实验的结果断点直接读取 PL310 会报 sticky error。继续运行后，固件 clean+invalidate L1 和 PL310，关闭 L2、MMU、I/D cache 与分支预测，失效 TLB、I-cache 和分支预测器，清除 ACTLR 的 SMP、广播和预取位，再关闭 SCU。`bkpt #1` 用于验证关闭状态。

默认构建采用双跑验证过的 XRGB8888、MMU-L1-L2、`-O3`、dirty flush、NEON 和 DDR CRC 验证。配置和实测见 [构建说明](docs/BUILD.md) 与 [硬件结果](BENCHMARK.md#c2-实验对照与状态)。

## C3 LVGL 与 FreeRTOS

`c3/CMakeLists.txt` 从只读的 LVGL 9.3 源码构建软件 draw engine。C3 专用入口为 `c3/c3_main.c`，C1/C2 保留 `app/main.c` 的 scene-engine 基准入口。ARM 与 `host_lvgl_ref` 共用 `lvgl_port/lv_conf.h`、`app/lvgl_scope_scene.c` 和 36 帧确定性输入。Host 使用普通内存作为 framebuffer，只生成期望图像 CRC 和主机参考输出，不计入 ARM 性能结果。

LVGL display 使用 2160 × 64 像素的双 partial draw buffer。XRGB8888 每个 buffer 为 552,960 B，RGB565 为 276,480 B。两种格式在裸机和 FreeRTOS 下使用相同 buffer 尺寸。全屏物理 DDR framebuffer 位于 `0x10000000`。像素格式、stride 和物理像素样本地址由每个归档清单记录。

Flush callback 按 dirty rectangle 的行执行 NEON 复制，缓冲区尾部使用字节复制。全部行复制完成后，`freescope_cache_clean_ranges()` 汇总各行，先 clean L1，再按 32 B 对齐 clean PL310，每次 callback 只执行一次 Cache Sync。LVGL 在 partial 模式下将较高 dirty 区域按 draw buffer 高度切成多个 callback，因此每个 callback 有一次 Cache Sync。各 callback 次数、dirty 像素数和 cache line 数在阶段结果中保存为累计值，同时报告 12 帧阶段的每帧均值。具体实测见 [C3 实板结果](BENCHMARK.md#c3-lvgl-实板结果)。

场景分为 `live_waveform`、`menu_interact` 和 `idle_clock`，每阶段 12 帧。时钟按 16 ms 确定性步进。Scope canvas、状态标签、菜单控件与 framebuffer 都由同一 LVGL scene 更新。Framebuffer CRC 在每阶段结束时与相同场景代码生成的 Host CRC 比较。OpenOCD 在 Breakpoint 1 通过 AHB-AP 读取已知非黑色 DDR 像素。

FreeRTOS 构建采用 Xilinx FreeRTOS 10.4.6 Cortex-A9 GCC port、`heap_4`、1 kHz Private Timer 和 GIC IRQ 29。`configUSE_TASK_FPU_SUPPORT=2` 为每个任务保留 VFP/NEON 上下文。单任务配置只运行 LVGL task；采集配置增加较高优先级的 1 kHz 任务，对 2048 个确定性输入样本执行 trigger search 与 64 个 min/max envelope bucket。该负载在 CPU0 上执行，用于比较 RTOS 调度影响。

FreeRTOS 在写入结果和完成 L1/L2 clean 后停止 Private Timer、关闭 GIC distributor 与 CPU interface，再 mask IRQ/FIQ。Breakpoint 1 保留 MMU、L1/L2 与 SCU 启用，用于回读 OCM 结果和 DDR 像素。恢复后调用 `freescope_cache_disable()`，Breakpoint 2 验证 MMU、I/D cache、PL310 与 SCU 已关闭。两个断点和 peripheral teardown 状态均由运行脚本检查。

C3 构建清单保存 ELF 的 `main` 符号地址。`run_c3.py` 在 volatile image 下载后于该地址设置硬件断点，确认启动代码已完成 `.bss` 清零后再恢复执行。这样入口定位随各格式/模型的 ELF 符号地址变化，不需要改动 benchmark image 或依赖固定 PC。Benchmark 的 Breakpoint 1 (`bkpt #0`) 与 teardown Breakpoint 2 (`bkpt #1`) 继续独立检查。

六组实板实验分别覆盖 Bare Metal、FreeRTOS 单渲染任务、FreeRTOS 加 1 kHz acquisition task，以及 XRGB8888/RGB565。每组连续运行两次，三个阶段 CRC 均 3/3 PASS。`lv_mem_monitor_t` 峰值为 22,928 B，最大碎片率为 1%。各格式的 phase timing、RTOS 周期、栈/heap 使用、复跑差、`.text`、`.bss` 和 ELF SHA-256 见 [C3 结果表](BENCHMARK.md#c3-lvgl-实板结果)。所有 active phase 均未达到 30 FPS 的 headless DDR 帧预算，idle phase 则确认 11 帧无 flush。上述 FPS 不表示物理面板扫描速率。

# C4 real ScopeModel workload

C4 reuses the simulator `ScopeModel` and `ScopeView` with a 2160 × 1080 RGB565 LVGL display. The direct variants draw the waveform into PS DDR with a native RGB565 envelope renderer. Captures come from the HMCAD1511 `dsp::SignalPipeline` simulation and use prebuilt quad or single ADC records. C4-4 runs acquisition and UI tasks under FreeRTOS. The framebuffer resides at `0x10000000`; the result block and cache teardown snapshot reside in OCM. The runner is restricted to volatile PS RAM and checks boot mode before download.

C4c enables MMU, L1 and L2 in the C4 target and shares a fixed benchmark clock and baked Barlow A8 font between Host and ARM. Quad mode shows four 250 MS/s channels at 200 mV/div and 1 µs/div. Single mode shows one 1 GS/s channel at 200 mV/div and 200 ns/div. In steady state the direct renderer restores previously drawn spans and cleans the changed RGB565 ranges. The idle phase retains the last capture and updates a 130 × 84 clock rectangle on its final frame. The encoder writes the verified RGB565 frame to the reserved RLE buffer at `0x11000000` after the timed phases.
