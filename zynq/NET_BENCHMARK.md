# N1 内置示波器网口服务器实板性能基线

日期：2026-12-01

## 1. 构建与硬件配置

- **目标镜像**：`zynq/build/arm-net/net_server.elf`（裸机单核 CPU0，666.67 MHz Cortex-A9 + MMU + L1 + PL310 L2 + CR 697094 + lwIP 2.1.1 RAW `NO_SYS=1`）
- **编译器与告警门禁**：Vitis 2022.2 `arm-xilinx-eabi-gcc.exe (GCC) 11.2.0`，选项 `-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O3 -ffreestanding -fno-builtin -fno-exceptions -Wall -Wextra -Wshadow -Werror`（`net_proto_tests` 启用 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror`），编译零告警通过。
- **代码体积与内存/拷贝层级**：`.text = 98,846 B`（`net_server.bin = 98,912 B`），应用层稳态路径零 `malloc` 分配。TCP 控制（2 KiB ACK 追踪环形缓冲）、TCP 波形（4×65,568 B ACK 追踪静态槽位环）、TCP `BENCH:SOURCE` 使用 `tcp_write(..., 0u)`（在应用层到 lwIP TCP 发送队列之间零拷贝、无 `PBUF_RAM` 负载拷贝；关闭连接时若存在未确认数据段则先同步 `tcp_abort()` 释放 lwIP 引用后再复用静态缓冲），UDP 波形使用静态 `pbuf_custom`；在最底层 GEM0 `linkoutput` 发送前执行一次 `pbuf_copy_partial()` 汇入 64 B 对齐的 TX DMA 缓冲并执行 L1→PL310 L2 clean。全套压测期间 lwIP `MEM` 峰值水位为 `5,760 B / 5,632 B`（512 KiB 池的 ~1.1%），且全部固定池（`MEM`、`PBUF_POOL`、`TCP_SEG` 及所有其他 `MEMP_*` 池合计 `pool_err`）错误计数均为 **0**。
- **最终构建指纹（SHA-256，与 `run-1` / `run-2` 归档强制校验绑定）**：
  - `net_server.elf`：`661fd5d0ef7cbe27a2fb5107aee449a7797a3ac413d6ec89fcc8619b866e6811`
  - `net_server.bin`：`6dea571f89ecd5311920717fd9a8b7720419b36f7a39875db0cf41a09cbcb061`
  - `ps_init.elf`：`9ddab0d0b74462233493a86fc1cc8f8ff65dedc5402fcd2d72019aa089f1451f`
  - `teardown_park_addr`：`0x001005ec`（`freescope_net_teardown_park` 符号地址）
- **板卡与链路**：XC7Z020 CLG400，单颗 512 MiB DDR3（400 MHz / 16 bit），GEM0（`0xE000B000`，IRQ #54，512 RX BD / 256 TX BD，INCR16，RX 硬件 IP/TCP/UDP 校验和卸载，ICMP 及 TX 使用软件校验），MDIO 地址 `1` 读回 PHY ID `0x001CC870`（严格限定访问标准 IEEE 802.3 Clause-22 寄存器 `0..15`）。DMA 描述符环位于 `0x08000000`（1 MiB Strongly-Ordered MMU section `0x080`），数据包与波形缓存位于 `0x08100000`（64 B 对齐 Cacheable WB-WA）。RJ45 千兆全双工直连 PC 网卡 `192.168.2.10/24` ↔ 板端 `192.168.2.1/24`（MAC `02:46:53:43:50:01`）。
- **加载方式**：`BOOT_MODE 0xF800025C = 0x00000000` 易失性 PS RAM 加载（每次启动前清除输出目录旧状态并校验三份镜像 SHA-256；原生 FT2232H MPSSE 写入并逐字节读回校验 `98,912 B` 用时 `2.500 s / 2.610 s`）。全程未执行任何 QSPI Flash 擦除/编程/写命令，未写 SD/EEPROM/eFuse，未下载 PL 比特流，未触碰 AD9361。

## 2. 最终镜像连续两次独立实板采集汇总（Run 1 / Run 2）

原始 JSON、OCM 启动/停机快照与 OpenOCD 日志归档于 `zynq/build/net/run-1/` 与 `zynq/build/net/run-2/`；`test_net_server.py` 强制核对 `start-status.json` 与 `net-build-manifest.json` 三份 SHA-256 一致后才写入 `results.json`。

| 测试项 | 指标 | Run 1 | Run 2 | 两跑差异（Run2 vs Run1） |
|---|---|---:|---:|---:|
| **原生 MPSSE 加载+校验** | 98,912 B 耗时 | `2.500 s` | `2.610 s` | `+4.40%` |
| **ICMP Ping（50 包）** | 成功率 / RTT（min/max/avg） | `50/50 (0% 丢包)` / `0/0/0 ms (<1 ms)` | `50/50 (0% 丢包)` / `0/0/0 ms (<1 ms)` | `0` |
| **SCPI-lite 控制与抗畸形/慢速压测（`:5025`）** | 命令集 + 嵌入 NUL 拒接 + 20× 断连/超长行 + 4 槽位饱和拒接第 5 连接与抗 trickle（4 s/8 s 注入）10 s 绝对行期限驱逐回收 | `PASS`（`NUL→ERR INVALID_LINE`，`ctrl_cli=4→5th rejected→trickle 4/4 evicted→1`） | `PASS`（`NUL→ERR INVALID_LINE`，`ctrl_cli=4→5th rejected→trickle 4/4 evicted→1`） | `0` |
| **无流量活跃服务工作占比（1 s 基线）** | `net_work_pct`（仅计有收发工作的迭代，非休眠空闲率） | `0.0%`（`31 / 973,665 µs`） | `0.0%`（`32 / 967,053 µs`） | `0` |
| **SCPI RTT（500 次 `BENCH:ECHO`）** | 均值 / P50 / P95 / P99 / 最大 | `514.42 / 519.3 / 553.4 / 597.6 / 1020.7 µs` | `528.69 / 520.6 / 621.5 / 711.9 / 866.4 µs` | 均值 `+2.77%` |
| **TCP 波形流（CRC ON）** | 1,000 帧 × 4ch × 4,096 点（16,416 B/帧） | **`2,049.34 FPS`**（`269.14 Mbps` / `33.64 MB/s`，1000/1000 CRC PASS，`net_work=98.97%`） | **`2,052.44 FPS`**（`269.54 Mbps` / `33.69 MB/s`，1000/1000 CRC PASS，`net_work=98.96%`） | `+0.15%` |
| **TCP 波形流（CRC OFF）** | 1,000 帧 × 4ch × 4,096 点（16,416 B/帧） | **`3,934.29 FPS`**（`516.68 Mbps` / `64.59 MB/s`，0 断帧，`net_work=97.59%`） | **`3,938.53 FPS`**（`517.24 Mbps` / `64.65 MB/s`，0 断帧，`net_work=97.87%`） | `+0.11%` |
| **TCP 未确认波形断连重连回归** | 流活跃期断连 + 立即重连收 50 帧 CRC32 | `PASS`（50/50 帧 `seq=0..49` + CRC PASS） | `PASS`（50/50 帧 `seq=0..49` + CRC PASS） | `0` |
| **UDP 波形流（2,000 FPS, CRC ON）** | 1,440 B/包，2 s，严格 `lost==0` | `22.88 Mbps`（3,998/3,998），`0.0%` 丢包，0 CRC 错，`net_work=8.32%` | `22.63 Mbps`（3,998/3,998），`0.0%` 丢包，0 CRC 错，`net_work=8.32%` | `-1.09%` |
| **UDP 波形流（5,000 FPS, CRC ON）** | 1,440 B/包，2 s，严格 `lost==0` | `57.38 Mbps`（9,979/9,979），`0.0%` 丢包，0 CRC 错，`net_work=20.70%` | `56.76 Mbps`（9,979/9,979），`0.0%` 丢包，0 CRC 错，`net_work=20.67%` | `-1.08%` |
| **UDP 波形流（10,000 FPS, CRC ON）** | 1,440 B/包，2 s，严格 `lost==0` | `114.20 Mbps`（19,907/19,907），`0.0%` 丢包，0 CRC 错，`net_work=41.30%` | `113.31 Mbps`（19,906/19,906），`0.0%` 丢包，0 CRC 错，`net_work=41.26%` | `-0.78%` |
| **UDP 波形流（20,000 FPS, CRC OFF）** | 1,440 B/包，2 s，严格 `lost==0` | `227.30 Mbps`（39,626/39,626），`0.0%` 丢包，`net_work=42.70%` | `224.70 Mbps`（39,623/39,623），`0.0%` 丢包，`net_work=42.65%` | `-1.14%` |
| **纯 TCP 吞吐：板 → 电脑（32 MiB）** | `BENCH:SOURCE`（`tcp_write` 零拷贝入队） | **`923.32 Mbps`**（`115.42 MB/s`，端到端 `0.2907 s`，板端 `source_us=290.8 ms`，`net_work=271.4 ms / 88.72%`） | **`934.38 Mbps`**（`116.80 MB/s`，端到端 `0.2873 s`，板端 `source_us=287.4 ms`，`net_work=279.9 ms / 96.20%`） | `+1.20%` |
| **纯 TCP 吞吐：电脑 → 板（32 MiB）** | `BENCH:SINK`（强断言 `sink_bytes == 33,554,432`） | **`336.83 Mbps`**（`42.10 MB/s`，端到端 `0.7970 s`，板端首末接收跨度 `sink_us=792.5 ms`，累计活跃工作 `net_work=272.4 ms / 33.51%`） | **`341.19 Mbps`**（`42.65 MB/s`，端到端 `0.7868 s`，板端首末接收跨度 `sink_us=779.6 ms`，累计活跃工作 `net_work=272.7 ms / 33.79%`） | `+1.29%` |
| **lwIP 全部池水位与错误（全套结束）** | `mem_max / mem_err / pbuf_err / seg_err / pool_err` | `5,760 B / 0 / 0 / 0 / 0` | `5,632 B / 0 / 0 / 0 / 0` | `0` 错误 |
| **GEM0 硬件与驱动错误（停机快照）** | `rx_drop/tx_drop/FCS/Align/RX_Res/RX_Ovr/TX_Urun/Spurious` | `0 / 0 / 0 / 0 / 0 / 0 / 0 / 0`（33,325 RX + 133,471 TX 帧） | `0 / 0 / 0 / 0 / 0 / 0 / 0 / 0`（36,480 RX + 133,473 TX 帧） | `0` |
| **优雅停机校验（`SYST:TEARDOWN`）** | 回复 TCP ACK 确认、`state=3`、`TXGO=0`、SVC `CPSR=0x60000193`、`PC=0x001005f0` ∈ `teardown_park`、GEM0/GIC/MMU/L1/L2/SCU 全关 | `PASS` | `PASS` | `0` |

## 3. 网络服务工作占比口径、调试记录与测试边界说明

1. **`net_work_pct`（网络服务活跃工作周期占比）口径说明**：
   - 本基线为单核裸机连续忙轮询架构（`net_main.c` 主循环不执行 `WFI` 休眠，CPU0 始终处于运行状态）。代码通过硬件 GTC（333.333 MHz）统计主循环内 `freescope_gem0_poll()` 或 `freescope_scope_server_poll()` 实际处理了网络收发/波形生成事件的迭代累计时间 `net_work_us`，与窗口总时间 `loop_total_us` 之比记为 `net_work_pct`。
   - **测量边界**：`net_work_pct` 仅表征**网络服务本身消耗的时间占比**（用于评估各类负载的计算密度与线性扩展性，例如 UDP 2k/5k/10k FPS CRC ON 呈 `8.32% → 20.70% → 41.30%` 线性增长），**不代表硬件休眠态意义上的 CPU 空闲率或最终系统算力余量**（空轮询期间 CPU 仍持续运行，且极短的 GEM0 ISR 置位耗时未单列）。真正的系统级 CPU 占用与余量将在 Phase 2（FreeRTOS 空闲任务 + ARM PMU 周期统计或中断唤醒 `WFI`）中独立测量。
2. **开发期调试观察（非归档对比数据）**：
   - 开发调优期间曾观察到两类经典问题并已固化进最终驱动：（a）`.dma_nc`（`0x08000000`）若映射为 `Normal Non-Cacheable (0x11C12)` 会因 PL310 写缓冲与 Device MMIO `STARTTX` 乱序导致单包发包竞态，改为 **Strongly-Ordered (`0x00000C02`)** 并增加 BD 读回屏障后消除；（b）将 `bsp/memory.c` 升级为 32-bit 对齐批量拷贝并配合 `INCR16` / 512 RX BD / RX 硬件 IP/TCP/UDP 校验和卸载后，消除了早期开发版本的 RX FIFO overrun。以上调试阶段早期数字未单独归档，**仅上述最终镜像 `661fd5d0...` 的 `run-1` / `run-2` 全零错误归档作为可审计证据**。
3. **测试边界与历史数据独立性说明**：
   - 以上 Run 1 / Run 2 实板数据全部来自最终镜像 `661fd5d0...` / `6dea571f...`，为 PS 内存 ↔ GEM0 ↔ 千兆网线 ↔ Windows 宿主机实测结果，不经过真实 HMCAD1511 / PL ADC DMA，也不代表与 LVGL 全屏渲染并发时的最终余量。
   - 此前 FreeSDR 计划文档中引用的 Linux 6.12 双核测速（`876.06 Mbps` 板→电脑）与本报告 `BENCH:SOURCE`（`923.32–934.38 Mbps`）属于**不同协议栈、不同负载工具与不同核数下的独立测量结果**，不作直接配对优劣结论；同硬件同脚本的配对 A/B 对比（裸机 vs FreeRTOS）将在 Phase 2 / C3 中开展。

## 4. Codex 6.2 Sol (`high`) 独立审核闭环记录

- **Round 1（`tmp/codex-out/N1_review_last.txt`）**：`REQUEST_CHANGES`（0 Blocker，2 High，7 Medium，1 Low）→ 全部闭环。
- **Round 2（`tmp/codex-out/N1_review_r2_last.txt`）**：`REQUEST_CHANGES`（1 Blocker，4 High，6 Medium，1 Low）→ 全部闭环。
- **Round 3（`tmp/codex-out/N1_review_r3_last.txt`）**：`REQUEST_CHANGES`（0 Blocker，1 High，2 Medium，4 Low）→ 全部闭环（含同步 `tcp_abort` 零拷贝关闭保护、5 连接饱和驱逐断言、`teardown_park` PC 与 SVC 校验）。
- **Round 4（`tmp/codex-out/N1_review_r4_last.txt`）**：`REQUEST_CHANGES`（0 Blocker，1 High，3 Medium，3 Low；安全边界/PHY/IRQ/MMU/缓存一致性/TCP 零拷贝生命周期全部 `PASS`）→ 全部闭环修复：
  1. `[High]` 将忙轮询指标更名为 `net_work_us / loop_total_us / net_work_pct`（网络服务活跃工作周期占比），撤销易误导的 CPU 空闲率与算力余量表述，明确真实 CPU 利用率留待 Phase 2 PMU / FreeRTOS idle 测量；
  2. `[Medium]` `scope_server.c` 新增 `line_start_cycles` 10 s 绝对未完成行期限（防止慢速 1 B trickle 刷新静默计时器绕过驱逐），`test_net_server.py` 实测在 4 s 与 8 s 主动注入 trickle 字节并验证 4/4 槽位仍被按期回收；
  3. `[Medium]` `scope_server.c` 与 `net_main.c` 将 `SYST:TEARDOWN` 停机条件绑定至 `ctrl_sent_cb` 确认 `"OK TEARDOWN\n"` 回复被 TCP ACK（1 s 超时兜底并置 `error_code=4`）；
  4. `[Medium]` 本报告将 PC→板 吞吐的端到端耗时 `elapsed_s`、板端首末接收跨度 `sink_us` 与累计活跃工作 `net_work` 严格分列，不混淆口径；
  5. `[Low]` `scope_proto.c` 拒绝嵌入 `\0` 及非法控制字符（`ERR INVALID_LINE\n`）并补充主机单测与实板测试；`CMakeLists.txt` 对 `net_server.elf` 与 `net_proto_tests` 启用 `-Werror`；调试期历史观察明确标注非归档对比数据；
  6. 完成最终 `-Werror` 镜像 `661fd5d0...` 的 Run 1 / Run 2 独立实板双跑回归（见上表）。
- **Round 5（`tmp/codex-out/N1_review_r5_last.txt`）**：**N1 范围内 0 Blocker、0 High**（全部硬件安全红线、PHY Clause-22、IRQ/GIC、MMU/DMA/L1/L2 缓存一致性、lwIP 单上下文、TCP 零拷贝关闭生命周期、固定池可观测性、波形帧 CRC/端序与 Run 1/2 镜像三哈希绑定全部 `PASS`）。报告中 1 条外部 High 为并发任务 C3 修改共享入口 `zynq/app/main.c` 导致的旧 `benchmark.elf` 重建问题（非 N1 修改）；N1 自身仅余 1 条边界 Medium（纯 `\r` 持续输入未计入未完成行期限，登记至 Phase 2 收口）及 1 条已即时清理的 Low（`run-2/status.json` 诊断残留已删除并加入脚本清理清单）。N1 满足“关闭全部 N1 Blocker/High 问题 + 最终镜像实板双跑回归通过”的基线结项门槛。

---

## 5. N2 嵌入式 Web 波形端（HTTP `:80` + RFC 6455 WebSocket + WaveHeader v2）实板验证

日期：2026-12-01

### 5.1 最终镜像与资源占用

- **目标镜像**：`zynq/build/arm-net/net_server.elf`（裸机单核 CPU0，MMU/L1/L2 + `-O3 -Werror` + lwIP 2.1.1 RAW，100% 向后兼容 N1 `:5025` / `:5026` / `:5027`）
- **代码与静态前端体积**：`.text = 138,446 B`（`net_server.bin = 138,512 B`），内置 MXO5 深色单页 Web 波形端 `zynq/net/web/index.html`（`17,102 B` 原始 HTML+CSS+JS，零外部 CDN）经 gzip-9 压缩为 **`6,063 B`** 放入 `.rodata`（SHA-256 `954df1cc7b2c206766e21fe6e4e629ffb9c67eb23a522afcf10d5244dc862ca4`），应用层稳态零 `malloc`。
- **最终构建指纹（SHA-256，绑定至 `zynq/build/net_n2/run-{1,2}/`）**：
  - `net_server.elf`：`bac2e0f4c33f3944f531453b4d970798450f35bd6779174b0e73b61fce6d61ba`
  - `net_server.bin`：`ffc6c00704e77ba27a535bc17922fce64280d7ba718cfae5e56b0a6879118e25`
  - `ps_init.elf`：`9ddab0d0b74462233493a86fc1cc8f8ff65dedc5402fcd2d72019aa089f1451f`

### 5.2 N2 + N1 全量连续双跑实板汇总（`zynq/build/net_n2/run-1` / `run-2`）

| 测试项 | 指标 | Run 1 | Run 2 | 结论 |
|---|---|---:|---:|---|
| **原生 MPSSE 加载+逐字节校验** | `138,512 B` 耗时 | `3.609 s` | `3.579 s` | PASS |
| **纯 `\r` 10 s 期限驱逐**（收口 N1 R5 Medium） | 0/4/8 s 注入 `\r`，绝对期限驱逐 | `10.73 s` 驱逐 | `10.72 s` 驱逐 | PASS |
| **HTTP `:80` 静态资源与边界校验** | `GET /`（gzip `6,063 B`）、`/health`、`/api/status`、`404`/`405`/`431`、非法 WS 握手 `400`、10 s HTTP 头 trickle 驱逐 | 全通过 | 全通过 | PASS |
| **WebSocket `/ws`（RFC 6455 + v2 96 B 帧头）** | 握手、`*IDN?`/`STATE?`/动态调档响应、`Ping→Pong`、**60 FPS v2 波形流 160/160 帧 CRC32**、未掩码帧 1002 拒接、10 s 半帧 trickle 驱逐、慢客户端背压隔离（并发快客户端 2 s 收 `118/117` 帧） | 全通过 | 全通过 | PASS |
| **真实浏览器直连 `http://192.168.2.1/`** | 真实浏览器实测（`1440×900`） | 稳定 **`60 FPS · 2.01 Mbps`**，累计 **`4,934` 帧 / `0` 丢帧**、lwIP 峰值 `928 B`、`0` 控制台错误、可拖拽 `X1/X2/Y1/Y2` 光标与实时 `Δt`/`1/Δt`/`ΔV`、四通道实时 `Vpp/Freq/RMS/Mean` 读数 | — | PASS |
| **Ping（50 包）** | 成功率 / RTT | `50/50`，`0 ms` | `50/50`，`0 ms` | PASS |
| **SCPI RTT（500 次 `BENCH:ECHO`）** | 均值 / P95 / P99 | `512.71 / 561.1 / 586.4 µs` | `525.86 / 566.9 / 624.5 µs` | PASS |
| **TCP 波形流（1,000 帧 × 4ch × 4,096 点）** | CRC ON / CRC OFF | `2,052.29 / 3,962.93 FPS`（`520.44 Mbps`） | `2,047.66 / 3,948.76 FPS`（`518.58 Mbps`） | PASS |
| **UDP 波形流（2k / 5k / 10k / 20k FPS）** | 丢包率 / CRC 错误 | 全 `0.0%` 丢包 / `0` 错（`22.9–225.6 Mbps`） | 全 `0.0%` 丢包 / `0` 错（`22.7–227.2 Mbps`） | PASS |
| **纯 TCP 双向 32 MiB 吞吐** | 板→电脑 / 电脑→板 | **`929.85 / 359.65 Mbps`** | **`929.84 / 345.98 Mbps`** | PASS |
| **lwIP 池水位与全部错误 / GEM0 硬件错误** | `mem_max` / `*_err` / `hw_*` | `5,632 B` / `0` / `0` | `5,632 B` / `0` / `0` | PASS |
| **优雅停机（`SYST:TEARDOWN`）** | `state=3`、`TXGO=0`、`PC=0x00100650`、`CPSR=0x60000193`、MMU/L1/L2/SCU/GIC/GEM0 全关 | PASS | PASS | PASS |

### 5.3 N2 独立只读代码与安全审查闭环

- **Round 1（`tmp/scripts/N2_review_r1_last.txt`）**：**0 Blocker / 0 High**，2 Medium（WS 半帧慢速 trickle 占位；Web 前端拖拽光标与四通道实时测量未补齐）+ 2 Low（规范 16 B Base64 Key 与逗号分隔 `Connection` token 校验；ARM32 64 位帧长移位转 `uint64_t`）→ 全部修复并补齐单测与实板测试。
- **Round 2（`tmp/scripts/N2_review_r2_last.txt`）**：**0 Blocker / 0 High**（硬件安全、lwIP 零拷贝生命周期、HTTP/WS 慢速驱逐与归档绑定全部 `PASS`），顺手收口 `parse_decimal` 溢出检查、RFC 6455 Close 1 字节/保留码校验、合并 `CH<1..4>` 分支及前端 `Depth` 下拉框不因全局 `4096` 置空，随后完成最终镜像 `bac2e0f4...` 的 Run 1 / Run 2 全量实板回归通过。
