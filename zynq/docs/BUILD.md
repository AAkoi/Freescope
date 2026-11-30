# 构建和运行

在 `G:\Freescope\zynq` 执行：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\build.ps1
```

默认构建 `-O2`、XRGB8888、每场景 12 帧。可以用 `-Optimization O3` 或 `-Optimization Os`，也可以用 `-PixelFormat RGB565`。脚本先构建 `host_ref` 并更新 `app/expected_crc.h`，然后构建 `benchmark.elf` 和 OCM 中运行的 `ps_init.elf`。LVGL 9.3 源目录只读引用 `simulator/build-pc2/_deps/lvgl-src`，本工程没有修改 simulator。

先扫描链：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\scan_jtag.ps1
```

硬件运行入口只接受冷启动 JTAG 模式，且只下载 PS ELF 到 OCM/DDR，不加载 PL 位流、不写 QSPI/SD/FTDI EEPROM/eFuse：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\run_hardware.ps1 -Repeats 2
```

结果读回后使用：

```powershell
python .\scripts\parse_results.py .\build\hardware-run\run-1\results.bin .\BENCHMARK.md --repeat .\build\hardware-run\run-2\results.bin
```

如果启动模式寄存器低四位非零，脚本会在下载前停止并把寄存器值写入错误信息。不要把 `host_ref` 的时间当作 ARM 或物理显示时间。
