# C1 基准结果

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

## 硬件结果

本轮没有硬件表。JTAG TAP 扫描实际成功，但启动模式寄存器读为 `0x00000005`，不满足 FreeSDR 文档规定的冷启动 JTAG 低四位为 0。后续 DAP 读回又得到 `AHB AP IDR=0x00000000`，所以没有执行 PS 初始化、ELF 下载或结果区回读。

没有硬件帧时间、CPU 周期、DDR 带宽或 headless FPS 数字可以报告。headless framebuffer FPS 也不会被解释为物理显示 FPS。

硬件恢复后，`scripts/run_hardware.ps1 -Repeats 2` 会在每次易失运行后把 `results.bin` 保存到 `build/hardware-run/run-*`，再用 `scripts/parse_results.py` 生成本表的硬件部分。
