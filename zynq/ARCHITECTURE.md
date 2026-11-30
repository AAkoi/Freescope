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

每帧先读取 Cortex-A9 Global Timer，绘制完成后清理整个 framebuffer 的 D-cache，再读取结束时间。结果同时保存渲染周期、缓存清理周期、均值/最小值/最大值/P95 微秒、渲染 FPS、framebuffer FPS、CRC32、固定池大小和堆使用量。framebuffer FPS 的终点是缓存清理返回，不能当作物理显示刷新率。

结果结构放在 OCM `0x00020000`，长度不超过 `0x1000`。代码和向量从 DDR `0x00100000` 开始，栈顶为 DDR `0x00200000`。栈最初放在 OCM `0x0003f000`，2026-11-30 首次硬件运行在 `0x0003efdc` 触发数据中止，说明低地址 OCM 别名只覆盖 192 KB；栈因此移到已由 `ps_init.elf` 初始化的 DDR。`ps_init.elf` 是独立的 OCM 初始化镜像，只调用归档的 `ps7_init()`，不包含 PL 下载动作。

## 场景

共享场景包括全屏填充、矩形、图像 blit、Barlow 文本、alpha blend、移动图像、partial refresh、full refresh、多 widget 动画和等效 scope 波形加网格。当前 scope 场景是等效绘制，因为 simulator 的 C++ view 不是可直接链接的 C 库。
