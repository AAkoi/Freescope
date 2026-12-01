# 构建和运行

在 `G:\Freescope\zynq` 执行默认构建：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\build.ps1
```

默认参数为 XRGB8888、`-O3`、每场景 12 帧、`MMU-L1-L2`，启用 dirty flush、NEON 和 DDR CRC 验证。这是 C2 中平均 framebuffer 帧时间最低的 XRGB8888 配置。构建先生成 `host_ref`，要求 XRGB8888 与 RGB565 合计输出 20 行 CRC，再构建 `benchmark.elf` 和 `ps_init.elf`。实测、复跑差值和 ELF SHA-256 见 [BENCHMARK.md](../BENCHMARK.md#c2-实验对照与状态)。

## 构建选项

| PowerShell 参数 | 取值 | 用途 |
|---|---|---|
| `-Optimization` | `O2`、`O3`、`Os` | 编译优化级别 |
| `-PixelFormat` | `XRGB8888`、`RGB565` | framebuffer 像素格式 |
| `-CacheMode` | `Legacy`、`MMU-L1`、`MMU-L1-L2` | MMU、L1 与 PL310 配置 |
| `-DirtyFlush` | 默认开启 | `partial_refresh` 首帧全屏清理，后续按旧位置和新位置清理脏矩形 |
| `-UseNeon` | 默认开启 | 启用 fill、逐行 blit、alpha blend NEON 内核 |
| `-VerifyDdr` | 默认开启 | 每个场景清理后失效 framebuffer cache lines，再从 DDR 读取并计算 CRC |
| `-Frames` | 1 到 64 | 每个场景的帧数，默认 12 |

在 PowerShell 会话内直接调用 `& .\scripts\build.ps1` 时，可用 `-DirtyFlush:$false`、`-UseNeon:$false` 或 `-VerifyDdr:$false` 关闭相应选项。对应的 CMake 变量为 `FREESCOPE_OPTIMIZATION`、`FREESCOPE_CACHE_MODE`、`FREESCOPE_DIRTY_FLUSH`、`FREESCOPE_USE_NEON` 和 `FREESCOPE_VERIFY_DDR`。缓存模式中，`Legacy` 关闭 MMU，`MMU-L1` 启用 MMU 和 L1，`MMU-L1-L2` 再启用 PL310。更多页表和缓存顺序见 [ARCHITECTURE.md](../ARCHITECTURE.md)。

单独构建 RGB565、MMU 与双级缓存配置：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command '& .\scripts\build.ps1 -Optimization O2 -PixelFormat RGB565 -CacheMode MMU-L1-L2 -DirtyFlush:$false -UseNeon:$false -VerifyDdr'
```

构建并执行一个有独立归档的两次硬件实验：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command '& .\scripts\build.ps1 -Optimization O2 -PixelFormat XRGB8888 -CacheMode MMU-L1 -DirtyFlush:$false -UseNeon:$false -VerifyDdr -ExperimentName c2_1a_mmu_l1_xrgb8888_o2 -RunHardware'
```

`-RunHardware` 需要指定 `-ExperimentName`。仅指定 `-ExperimentName` 时归档构建产物。硬件双跑把 `run-1`、`run-2` 和 `hardware-results.md` 一并保存到 `build/c2/<exp_name>/`。清单包含 `.text` 字节数、构建参数和 SHA-256。

## 硬件运行

实验入口使用 D2XX/OpenOCD PS RAM 流程。每次下载前读取 `BOOT_MODE 0xF800025C`，仅在低四位为 0 时继续。第一个断点读取 SCTLR、TTBR0、DACR、OCM 结果及 SCU/PL310 寄存器快照，并通过 AHB-AP 回读一个物理 DDR framebuffer 像素。脚本跳过 `bkpt #0`，恢复运行至 `bkpt #1`，确认 MMU、I/D cache、SCU、PL310 已关闭。每次运行保留 `openocd.log`、`results.bin` 与 `teardown-results.bin`，要求十个场景均通过 CRC。场景执行超时默认 180 秒，收尾断点超时 10 秒。

不经构建脚本单独运行当前 ARM build 时可指定输出目录：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\run_hardware.ps1 `
  -ArmBuild .\build\arm -Output .\build\hardware-run -Repeats 2
```

解析已有结果的命令如下：

```powershell
python .\scripts\parse_results.py .\build\hardware-run\run-1\results.bin `
  .\BENCHMARK.md --repeat .\build\hardware-run\run-2\results.bin
```

`host_ref` CRC 是预期图像参考。它的执行时间不用于 ARM 性能数据。headless framebuffer FPS 也不表示物理显示刷新率。

## C3 LVGL 与 FreeRTOS

C3 构建使用独立入口和归档目录，不调用 C1/C2 的 `scripts/build.ps1`。C3 ARM 入口为 `c3/c3_main.c`，C1/C2 的 `app/main.c` 入口独立保留：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_c3.ps1 `
  -ExperimentName c3_1a_bm_lvgl_xrgb8888 -Model BareMetal -PixelFormat XRGB8888
```

增加 `-RunHardware -Repeats 2` 会依次执行两次 PS RAM 硬件运行，并把 ELF、Host CRC 参考、构建清单、OpenOCD 日志、OCM 结果和 teardown 快照写入 `build/c3/<exp_name>/`。硬件入口会先检查 `BOOT_MODE 0xF800025C` 低四位为 0。它会比对 3 个阶段的 Host CRC、AHB-AP 物理 DDR 样本、Breakpoint 1 的启用状态和 Breakpoint 2 的关闭状态。构建清单记录 ELF 的 `main` 符号地址，运行脚本在该入口设置硬件断点，验证启动代码完成 `.bss` 清零后再继续。

构建六组 C3 实板实验：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\run_c3.ps1 -Repeats 2
```

单独运行已有 C3 归档时，可调用：

```powershell
python -B .\scripts\run_c3.py --archive .\build\c3\c3_1a_bm_lvgl_xrgb8888 --repeats 2
```

`-Model` 可设为 `BareMetal`、`FreeRTOSSingle` 或 `FreeRTOSAcq`。`-PixelFormat` 可设为 `XRGB8888` 或 `RGB565`。C3 使用相同的 2160 × 64 双 draw buffer 行数，格式对应的字节数、LVGL CRC、`.text`、`.bss` 和 ELF SHA-256 写入归档清单。结果中的 FPS 是 headless framebuffer 到 DDR 的时间换算，不代表物理显示刷新率。FreeRTOS+C3 采集模式以单核高优先级任务模拟 1 kHz 负载，不代表 PL 或第二个 Cortex-A9 核的实测吞吐。

六组 C3 实板结果已完成双跑，逐阶段数据、FreeRTOS 调度开销、内存、复跑差及 ELF 哈希见 [BENCHMARK.md 的 C3 结果](../BENCHMARK.md#c3-lvgl-实板结果)。C1/C2 默认构建仍通过 `scripts/build.ps1`，`host_ref` 两种格式合计 20/20 CRC PASS。

# C4 real waveform build and run

Build one C4 variant and generate its host framebuffer reference with:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_c4.ps1 -ExperimentName c4_2_scope_fastpath_quad_1gsps
```

Run all five C4 variants twice from volatile PS DDR with:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\run_c4.ps1 -Repeats 2 -DumpC4_2Framebuffer
```

Use Windows CMake, MinGW and Ninja for the Host build. The ARM build uses Vitis 2022.2. The runner checks `BOOT_MODE 0xF800025C`, compares all three phase CRCs, reads a known non-black pixel through AHB-AP and checks both breakpoint snapshots. Pass `-PsInitialized` only when reusing an initialized PS DDR session. Per-run binaries, snapshots, logs and the two-repeat report are archived under `build/c4/<experiment>/verified/`.

`-DumpC4_2Framebuffer` uses native AHB-AP streaming at Breakpoint 1. It reads the 16-byte header at `0x11000000` and then the RLE payload. After CRC and byte-for-byte verification it writes `build/c4/c4_2_hw_framebuffer.bin`, `build/c4/c4_2_hw_framebuffer.png` and `build/c4/c4_2_host_ref.png`. [C4c hardware evidence](../BENCHMARK.md#c4c-real-scopemodel-workload-on-zynq-7020)
