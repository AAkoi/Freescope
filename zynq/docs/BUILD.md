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
