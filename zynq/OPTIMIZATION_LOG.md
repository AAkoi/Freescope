# 优化记录

## 2026-11-30 基线

- 代码和主机参考已用 `-O2` 构建。`benchmark.elf` SHA-256 记录在 `build/arm/build-manifest.json`。
- host_ref 已实际绘制十个场景、两种格式、每场景 12 帧，生成的 CRC 只用于目标比对，不是硬件时间。
- 硬件运行未开始，原因见 `PROJECT_STATUS.md`。以下是待硬件恢复后的实验计划，没有把预期收益写成实测收益。

## 待做实验

| 优先级 | 变量 | 预期观察 | 预期收益 | 成本 |
|---|---|---|---|---|
| 1 | 对比 XRGB8888 与 RGB565 | 全屏写入和 full refresh 的 framebuffer FPS、flush 周期变化 | RGB565 理论写入量减半，收益受缓存/DDR 仲裁限制 | 每种格式各跑两次，需 JTAG 冷启动 |
| 2 | `-O2`、`-O3`、`-Os` | CPU 周期、代码大小与缓存命中变化 | 主要影响文本、alpha 和 scope 逐像素循环 | 三次构建、每次两次硬件回读 |
| 3 | 对比整帧 cache clean 与按 dirty rectangle clean | partial refresh 的 flush 周期变化 | partial refresh 可能减少 DDR 写回 | 需要维护 dirty 区间并验证 CRC |
| 4 | `memset`/`memcpy` 与 NEON 版本 | fill、image blit 的 CPU 周期和 DDR 读写比例 | 可能降低填充和拷贝开销 | 新增汇编、需逐格式 CRC 校验 |
| 5 | alpha blend 的通道布局和预乘格式 | alpha 场景周期 | 减少乘法或改善局部性 | 需保持 XRGB/RGB565 结果一致 |
| 6 | framebuffer 起始地址与 DDR bank/HP 访问关系 | 是否出现地址相关带宽差异 | 只在出现 bank 冲突时有收益 | 改固定地址前要重新验证与代码区不重叠 |

当前没有执行上述实验，也没有硬件 FPS、CPU 周期或 DDR 实测带宽可供排序。
