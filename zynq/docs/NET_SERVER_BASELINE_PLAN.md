# N1 研发任务计划：内置示波器网口服务器基线建设

- **任务编号**：`N1`
- **任务名称**：内置示波器网口服务器基线建设（Zynq-7020 PS GEM0）
- **创建日期**：2026-11-30
- **任务状态**：已完成（Phase 1 裸机基线结项；`-Werror` 最终镜像 Run 1/2 实板双跑全部通过，5 轮 Codex `gpt-6.2-sol` `high` 审查后 N1 范围内 0 Blocker / 0 High）
- **代码审核机制**：实现完成后交由后台 Codex CLI（`gpt-6.2-sol`，`model_reasoning_effort="high"`）执行只读深度审核，审核通过并关闭全部 Blocker/High 问题后方可验收结项。

---

## 1. 既有性能实测复盘与技术路线决策（裸机 vs FreeRTOS）

### 1.1 已有实板测试数据汇总

1. **Zynq-7020 裸机图形与缓存基线（`zynq/build/c2/`，2026-11-30，2160×1080，每组连续双跑，10/10 CRC32 + 物理 DDR 样本校验 + 完整缓存关闭收尾）**：

| 实验 | 架构/配置 | 平均 framebuffer（ms/帧） | 平均 headless FPS | 相对 C1 加速 | `scope` FPS | `partial_refresh` FPS |
|---|---|---:|---:|---:|---:|---:|
| C1 基线 | 裸机，MMU 关，XRGB8888，`-O2` | 200.839 | 4.979 | 1.00× | 5.585 | 36.563 |
| C2-1a | 裸机，MMU+L1，XRGB8888，`-O2` | 28.717 | 34.906 | 6.99× | 37.091 | 110.238 |
| C2-1b | 裸机，MMU+L1+L2，XRGB8888，`-O2` | 25.909 | 38.606 | 7.75× | 38.367 | 71.469 |
| C2-2 | 裸机，MMU+L1+L2，RGB565，`-O2` | 20.156 | 49.600 | 9.96× | 50.019 | 127.364 |
| C2-3 | 裸机，MMU+L1+L2，dirty flush，RGB565，`-O2` | 19.687 | 50.815 | 10.20× | 50.047 | 317.675 |
| C2-4 | 裸机，MMU+L1+L2，dirty flush，XRGB8888，`-O3` | 21.112 | 47.368 | 9.51× | 46.398 | 268.130 |
| **C2-5 (XRGB8888)** | **裸机，MMU+L1+L2 + `-O3` + dirty flush + NEON** | **20.391** | **49.064** | **9.85×** | **46.536** | **271.212** |
| **C2-5 (RGB565)** | **裸机，MMU+L1+L2 + `-O3` + dirty flush + NEON** | **11.599** | **86.191** | **17.32×** | **81.171** | **461.624** |

2. **本板 Zynq-7020 网口实板测试（`G:\freesdr\freesdr-fw\docs\hwtest\`）**：
   - **裸机 OCM MAC/PHY 回环（2026-10-29）**：10/100/1000 Mbps 全通过，共 1680 包 / 853,920 字节零误码；确认 MDIO 地址 `1` 读回 PHY ID `0x001CC870`（与 RTL8211F 预期 `0x001CC916` 不同，**必须仅使用标准 IEEE Clause-22 寄存器，严禁写入厂商专有扩展页寄存器**）。
   - **Linux 6.12 实网吞吐（2026-11-03 / 11-04）**：
     - 单核 TCP：PC→板 `633.92 Mbps`（79.24 MB/s），板→PC `549.09 Mbps`（68.64 MB/s，单核 CPU 97.84%）。
     - 双核绑核零拷贝 TCP（RX ring 2048，IRQ CPU0 / iperf CPU1）：PC→板 **`625.72 Mbps`（78.22 MB/s）**，板→PC **`876.06 Mbps`（109.51 MB/s）**，0 重传，硬件 FCS/CRC/overrun 增量全为 0。
     - 单核 UDP（1472 B，1 MiB buffer）：PC→板 `289.90 Mbps` 0 丢包，板→PC `224.76 Mbps` 0 丢包（单核 CPU 99.97%）。

3. **FreeRTOS 历史数据核查结论**：
   - 截至 2026-11-30，`zynq/TASKS.md` 中的 **C3（FreeRTOS 与裸机实板对比）尚未执行**，本板目前**没有** FreeRTOS 实板性能数据。

### 1.2 架构决策：Phase 1 选「裸机 + lwIP 2.1.1 RAW」，Phase 2 做「FreeRTOS 同场 A/B 对照」

**最终拍板**：**N1 基线建设采用「裸机（Bare-Metal）+ MMU/L1/L2 + `-O3` + lwIP 2.1.1 RAW API (`NO_SYS=1`)」**，同时强制业务协议层与 OS/传输层解耦，在后续 Phase 2（与 C3 联动）接入 `freertos10_xilinx_v1_12` + `lwip211` (`NO_SYS=0`) 进行同条件 A/B 实板对比。

**决策依据**：
1. **已有最高实板确定性与吞吐基础在裸机侧**：C2b 已将裸机 `MMU + SCU + L1 + PL310 L2 (含 CR 697094)` 的初始化、范围缓存清理与安全 teardown 完全跑通，两跑抖动 `< 0.35%`，XRGB8888 达 `49.06 FPS`、RGB565 达 `86.19 FPS`。
2. **零调度开销的纯粹硬件性能基线**：lwIP RAW API 事件回调模式没有 `tcpip_thread` 邮箱投递、线程切换、栈拷贝和 tick ISR 抖动，能先摸清 Zynq-7020 单核 GEM0 + lwIP 的真实吞吐与 P95 延迟上限，避免在没有裸机基准前把 RTOS 开销和驱动/缓存问题混在一起排查。
3. **开发与实板迭代闭环极短**：裸机 ELF 仅数百 KB，经现有 FT2232H D2XX/OpenOCD 加载到 DDR 只需数秒；相比 Linux FIT（11.78 MB，下载校验 > 300 s）可提升数十倍调试效率。
4. **平滑兼容后续 FreeRTOS / 双核 AMP**：只要将示波器控制命令解析（SCPI-lite/JSON）、二进制波形帧封装、波形缓冲区管理做成**零分配、无 OS 依赖的纯 C/C++ 核心模块**（延续 `dsp/` 和 `simulator/` 的纯度规范），后续切 FreeRTOS Socket 或双核 AMP（CPU0 跑采集+网口，CPU1 跑 UI+DSP）只需替换薄传输适配层，无需重写业务核心。

---

## 2. 当前任务环境与烧录条件实测核验（2026-11-30 18:51）

| 检查项 | 实测状态 | 实测证据 / 细节 | 对 N1 任务的影响 |
|---|---|---|---|
| **JTAG 易失性 RAM 加载** | **✅ 完全就绪** | FT2232H A 通道在线（`Dual RS232-HS A`，loc 529，`mpsse_sync=true`）；`IDCODE=0x4ba00477`，`DP CTRL/STAT=0xf0000000`，`AHB AP IDR=0x44770001`，`BOOT_MODE 0xF800025C = 0x00000000`（JTAG 模式） | 可直接复用 `ps_init.elf` + D2XX/OpenOCD 流程把 `net_server.elf` 加载到 DDR 执行并回读 OCM 状态 |
| **千兆物理网口链路** | **✅ 物理层就绪** | PC 网卡 `以太网`（Realtek PCIe GbE）**Up / 1 Gbps**，IP `192.168.2.10/24`；当前 `ping 192.168.2.1` 超时（正常，因板端尚未运行网口固件） | 启动 `net_server.elf`（配 `192.168.2.1/24`）后即可直接在 PC 上做 Ping / TCP / UDP / 示波器协议实测 |
| **永久 QSPI Flash 烧录** | **❌ 当前不可用（硬件阻塞）** | `Flash单独实测` 确认板载 W25Q256 的 **IO0/IO1 与 MIO2/MIO3 反接**，硬 QSPI 无法冷启动；UART1 存在历史方向异常；本机 XSCT/hw_server 未识别板载 FT2232H（`targets` 为空） | **严禁写入 QSPI/SD/FTDI EEPROM/eFuse**；本任务全流程采用易失性 RAM 运行 |
| **交叉编译与 BSP/协议栈** | **✅ 全部就绪** | Vitis 2022.2：`arm-none-eabi-gcc 11.2.0`、`standalone_v8_0`、`emacps_v3_17`、`scugic_v5_0`、`lwip211_v1_8`、`freertos10_xilinx_v1_12`；OpenOCD `0.12.0+dev`；CMake 3.29.3 / Ninja 1.12.1 / Python 3.11.9 | 无需额外联网下载第三方协议栈，全部基于本地可复现版本构建 |
| **后台代码审核工具** | **✅ 就绪** | `G:\WindowsApps\OpenAI.Codex_26.1120.6357.0_x64__2p2nqsd0c76g0\app\resources\codex.exe`（`v0.171.0-alpha.13.2`），支持 `codex exec` + `gpt-6.2-sol` + `-c model_reasoning_effort="high"` | 代码完成后可一键后台拉起 Codex 6.2 Sol High 只读审核 |

### 安全红线（全程不可违背）
1. **严禁**执行 QSPI Flash 擦除/编程/写命令，**严禁**写入 SD 卡、FTDI EEPROM、eFuse 或任何持久存储。（注：共享的 Vivado 生成 `ps7_init.c` 中 `0xE000D000[19]` 仅配置 `HOLD_B_DR=1` 引脚保持控制位，不向 QSPI Flash 发送任何读写/擦除命令，属合法 PS 引脚初始化配置。）
2. **严禁**下载 PL 比特流，**严禁**配置或驱动 AD9361 LVDS 引脚/时钟。
3. **严禁**向实测 PHY ID `0x001CC870` 写入任何厂商专有扩展页寄存器（仅用标准 IEEE 802.3 Clause-22 寄存器 0..15）。
4. 每次易失性运行前强制校验 `BOOT_MODE (0xF800025C) & 0xF == 0`；测试结束支持干净 teardown（停 GEM0 DMA 并确认 `TXGO==0`、关 GIC 中断、clean+invalidate L1/L2、关 MMU/SCU/PL310，停在 SVC `wfi`）以免污染下一次 JTAG 会话。
5. 严禁伪造硬件数据，所有吞吐/延迟/丢包/内存数据必须来自实板抓包与 OCM/协议统计归档，并与对应 ELF/BIN 的 SHA-256 绑定。

---

## 3. 系统架构与内存/缓存设计

### 3.1 分层架构

```text
PC 客户端 (Python 压测/控制脚本 / 未来上位机)
        │  1 Gbps RJ45 直连 (192.168.2.10 <-> 192.168.2.1)
        ▼
┌──────────────────────────────────────────────────────────┐
│  Zynq-7020 PS CPU0 (666.67 MHz, MMU + L1 + PL310 L2, -O3) │
├──────────────────────────────────────────────────────────┤
│  示波器网口服务层 (纯 C 状态机, 零动态分配, 独立可单测)        │
│   ├── 控制面 TCP :5025 (SCPI-lite 文本命令/查询/配置/自检)   │
│   ├── 数据面 TCP :5026 / UDP :5027 (定长头部二进制波形帧流)  │
│   └── 诊断遥测接口 (OCM 0x00020000 镜像 + 网口 STAT? 查询)  │
├──────────────────────────────────────────────────────────┤
│  模拟/DSP 波形数据源适配器                                   │
│   └── 对接静态波形缓冲 (后续无缝接入 dsp/ 与 PL ADC DMA)      │
├──────────────────────────────────────────────────────────┤
│  lwIP 2.1.1 RAW (NO_SYS=1, IPv4, ARP, ICMP, TCP, UDP)    │
│   └── 定制 xemacpsif 零拷贝/少拷贝适配 (GEM0 0xE000B000)   │
├──────────────────────────────────────────────────────────┤
│  BSP 层 (复用 C2b 验证资产 + 新增中断与网口支撑)              │
│   ├── startup.S / vectors.S (补齐 IRQ 分发至 GIC)          │
│   ├── mmu.c / cache.c (增设 1 MiB Non-Cacheable DMA BD 区) │
│   ├── gic.c (SCU GIC 0xF8F01000/0xF8F00100, GEM0 IRQ #54) │
│   ├── gem0_phy.c (MDIO 扫描 + Clause-22 自协商 + SLCR 时钟) │
│   └── timer.c (GTC 333.333 MHz 精确计时 + lwIP 毫秒时基)    │
└──────────────────────────────────────────────────────────┘
```

### 3.2 DDR/OCM 内存布局与缓存一致性规划（与图形基线零冲突）

| 地址区间 | 长度 | MMU 属性（1 MiB Section） | 用途与一致性规则 |
|---|---:|---|---|
| `0x00000000..0x0002FFFF` | 192 KiB | `NORMAL_NON_CACHEABLE` (`0x11C12`) | 低 OCM；`0x00020000` 保留 4 KiB 状态与遥测块供 OpenOCD 随时无损回读 |
| `0x00100000..0x007FFFFF` | 7 MiB | `NORMAL_WB_WA` (`0x15DE6`) | `net_server.elf` 代码、只读数据、`.data`/`.bss`、IRQ/SVC 独立栈（栈顶上移至 `0x00800000`，预留足够网络栈与协议状态空间） |
| `0x08000000..0x080FFFFF` | **1 MiB** | **`STRONGLY_ORDERED` (`0x00000C02`)** | **GEM0 RX/TX DMA 描述符环（BD Ring）专用区**（按 Xilinx `xemacpsif_dma.c` 规范绕过 PL310 写缓冲，彻底消除描述符写入与 MMIO `STARTTX` 竞态） |
| `0x08100000..0x08FFFFFF` | 15 MiB | `NORMAL_WB_WA` (`0x15DE6`) | 32 B 对齐的 RX/TX 数据包缓冲池、lwIP `PBUF_POOL` 及波形帧发送缓存；TX 前执行 L1+PL310 L2 `clean_range`，RX 后执行 `invalidate_range` |
| `0x09000000..0x09FFFFFF` | 16 MiB | `NORMAL_WB_WA` (`0x15DE6`) | 模拟采集/波形环形样本缓存（为后续对接 `dsp/` 与 PL DMA 预留） |
| `0x10000000..0x11FFFFFF` | 32 MiB | `NORMAL_WB_WA` (`0x15DE6`) | 保留给现有图形 framebuffer（2160×1080 双缓冲），本次不占用 |
| `0xE0000000..0xE02FFFFF`、`0xF8000000..0xF8FFFFFF` | 外设区 | `DEVICE_SHAREABLE` (`0x00C06`) | GEM0 (`0xE000B000`)、SLCR (`0xF8000000`)、SCU/GIC/GTC/PL310 (`0xF8F00000`) |

> **关键注意事项**：
> 1. GEM0 发送/接收硬件校验和卸载（TX/RX IP/TCP/UDP Checksum Offload）在 `XEMACPS` 硬件支持时开启，显著降低单核 CPU 负载。
> 2. 依据 FreeSDR 历史测速教训，RX 描述符数初始即配足（例如 `256`–`512` RX BD、`256` TX BD），lwIP `TCP_WND`、`TCP_SND_BUF`、`PBUF_POOL_SIZE` 按千兆链路 BDP 合理放大，避免默认小缓冲导致的丢包与重传。
> 3. GEM0 SLCR 时钟分频（`GEM0_CLK_CTRL 0xF8000140`）根据 PHY 自协商结果动态配置 1000/100/10 Mbps（与 `ps7_init.c` 的 IO PLL 1000 MHz 匹配：`1000M -> 125 MHz`，`100M -> 25 MHz`，`10M -> 2.5 MHz`）。

---

## 4. 内置示波器网口服务器协议基线（V1）

默认静态网络配置（与现有机台网卡 `192.168.2.10/24` 直接互通）：
- 板端 IP：`192.168.2.1/24`，网关 `192.168.2.10`，MAC：`02:46:53:43:50:01`（本地管理单播 MAC，区别于 FreeSDR 的 `02:46:53:44:52:01`）。

### 4.1 控制面：TCP 端口 `5025`（SCPI-lite 文本行协议，`\n` 结尾）
面向示波器远程控制与自动化测试，首版基线命令集：
- `*IDN?` → 返回 `Freescope,Z7020-NetBase,0001,v0.1-baremetal`
- `SYST:STAT?` → 返回运行模式、PHY ID、链路速率/双工、运行时间（GTC）、RX/TX 字节与包数、GEM 硬件错误计数（FCS/overrun/underrun）、lwIP 内存池水位、当前客户端数
- `SYST:TEARDOWN` → 触发优雅停机（停 GEM0/GIC、写回 OCM 汇总、关闭 MMU/L1/L2 后停在 `bkpt #1`），便于自动化脚本无重启连续复跑
- `ACQ:MODE <RUN|STOP|SINGLE>` / `ACQ:MODE?`
- `ACQ:RATE <Hz>` / `ACQ:DEPTH <points>`（默认 1024..16384 点，零动态分配）
- `CH<1..4>:STATE <ON|OFF>`、`TRIG:LEVEL <mV>`、`TRIG:EDGE <RISE|FALL>`
- `STREAM:START <TCP|UDP> [FPS]` / `STREAM:STOP`
- `BENCH:ECHO <bytes>` / `BENCH:SINK` / `BENCH:SOURCE <bytes>`（用于无业务干扰的纯 TCP 吞吐与 RTT 延迟基线采集）

### 4.2 数据面：TCP 端口 `5026` / UDP 端口 `5027`（固定 32 字节小端帧头 + 波形负载）
```c
typedef struct __attribute__((packed)) {
    uint32_t magic;          // 0x46535746 ('FSWF')
    uint16_t version;        // 1
    uint16_t header_bytes;   // 32
    uint32_t seq;            // 递增帧号，用于主机侧 100% 校验丢帧与乱序
    uint32_t timestamp_us;   // GTC 微秒时间戳
    uint8_t  channel_mask;   // bit0..3 对应 CH1..CH4
    uint8_t  sample_format;  // 0=int8, 1=int16(Q8.8)
    uint16_t flags;          // bit0=triggered, bit1=clipping, bit2=crc_valid
    uint32_t point_count;    // 每通道点数
    uint32_t payload_bytes;  // 紧随头部的有效负载字节数
    uint32_t payload_crc32;  // IEEE CRC32（可选开关，用于端到端完整性校验）
} freescope_wave_hdr_t;
```

---

## 5. 分阶段执行计划与验收门槛

| 阶段 | 目标与交付物 | 目录/文件规划 | 实板/主机验收标准 |
|---|---|---|---|
| **M0：工程骨架与主机协议单测** | 在 `zynq/` 新增独立目标 `net_server.elf`（不破坏既有 `benchmark.elf`），搭建 GIC/IRQ 向量、Non-Cacheable DMA MMU section、纯 C 协议解析器与帧打包器，以及主机侧协议单元测试 `net_proto_tests` | `zynq/net/`、`zynq/bsp/gic.[ch]`、`zynq/bsp/vectors.S`、`zynq/bsp/mmu.c`、`zynq/CMakeLists.txt`、`zynq/scripts/build_net.ps1` | 1. 严格编译（`-Wall -Wextra -Wshadow -fno-exceptions`）零告警；<br>2. `benchmark.elf` 与 `host_ref` 20/20 CRC 回归不受影响；<br>3. 主机协议单测（粘包/拆包/畸形命令/缓冲区溢出边界/CRC32）全部 PASS |
| **M1：GEM0 + PHY + lwIP Link & Ping 实板跑通** | 接入 Vitis `emacps_v3_17` + `lwip211_v1_8`（RAW 模式），仅用标准 Clause-22 驱动 PHY `0x001CC870`，配置 `192.168.2.1/24` 与 GTC 毫秒轮询；新增 `scripts/run_net_hardware.py` 易失性 RAM 启动脚本 | `zynq/net/gem0_driver.[ch]`、`zynq/net/lwip_port/`、`zynq/scripts/run_net_hardware.py` | 1. 实板 `BOOT_MODE=0` 启动，OCM 回读到 `PHY_ID=0x001CC870`、1000 Mbps Full-Duplex Link Up；<br>2. PC 端 `ping -S 192.168.2.10 -n 100 192.168.2.1` 100/100 通过，平均 RTT `< 1 ms`，0 丢包；<br>3. 发送停机信号后干净关闭 MMU/L1/L2，连续重跑 2 次无 JTAG 锁死 |
| **M2：内置示波器控制面 + 波形流实板联调** | 上线 TCP `:5025` 控制面、TCP `:5026` / UDP `:5027` 二进制波形流与确定性测试波形源；编写 PC 端自动化验证脚本 `zynq/scripts/test_net_server.py` | `zynq/net/scope_proto.[ch]`、`zynq/net/scope_server.[ch]`、`zynq/scripts/test_net_server.py` | 1. 全部控制命令闭环验证通过；<br>2. 连续接收 ≥ 1,000 帧 4 通道 4096 点波形流，`seq` 连续无断层、CRC32 100% PASS；<br>3. 恶意/超长/半包/频繁断连压测下板端零崩溃、无内存池泄漏 |
| **M3：性能基线采集与归档** | 在实板上完成 TCP 双向吞吐、UDP 波形推送无损速率、SCPI 命令 RTT（均值/P95/P99）、CPU 占用估算与硬件错误计数双跑采集，归档到 `zynq/NET_BENCHMARK.md` 与 `zynq/build/net/` | `zynq/NET_BENCHMARK.md`、`zynq/build/net/run-{1,2}/` | 1. 至少完成 2 次独立冷启动/重跑采集并记录复跑差；<br>2. 硬件 FCS/alignment/overrun 计数明确记录（目标 0 新增错误）；<br>3. 所有指标标注真实测量边界，不夸大、不混用主机数据 |
| **M4：后台 Codex 6.2 Sol High 代码审核闭环** | 将全部 N1 代码、构建脚本、测试脚本与实板结果交由后台 `codex exec`（`gpt-6.2-sol`，`high`）独立审核，逐项修复 Blocker/High/有效 Medium 缺陷并复测 | `tmp/scripts/review_N1.md`、`tmp/codex-out/N1_review.log`、`tmp/codex-out/N1_review_last.txt`、`zynq/AGENT_LOG.md` | 1. Codex 审核报告归档且全部 Blocker/High 项关闭；<br>2. 修复后重新通过编译、单测和实板双跑回归；<br>3. 更新 `zynq/TASKS.md` 与 `zynq/PROJECT_STATUS.md` |
| **M5（后续阶段，与 C3 联动）** | 在同一硬件与同一 `test_net_server.py` 负载下，构建 FreeRTOS (`freertos10_xilinx_v1_12` + `lwip211 NO_SYS=0`) 对照版，叠加模拟采集与 LVGL 渲染负载对比裸机 vs FreeRTOS 抖动与吞吐 | 规划为后续任务 `N2 / C3` | 输出同口径 A/B 实板数据表，确定最终产品态 OS 选型（裸机 / FreeRTOS / 双核 AMP） |

---

## 6. 后台 Codex 6.2 Sol High 审核工作流

为避免审核进程修改源码或误碰硬件，**后台代码审核统一采用只读沙箱（`-s read-only`）+ 模型 `gpt-6.2-sol` + 推理等级 `high`**，提示词固化于 `tmp/scripts/review_N1.md`，日志输出至 `tmp/codex-out/N1_review.log` 与 `tmp/codex-out/N1_review_last.txt`。

### 6.1 启动命令模板（代码实现完成后触发）

```powershell
$CX = 'G:\WindowsApps\OpenAI.Codex_26.1120.6357.0_x64__2p2nqsd0c76g0\app\resources\codex.exe'
New-Item -ItemType Directory -Force -Path 'G:\Freescope\tmp\codex-out' | Out-Null
Get-Content -Raw -Encoding UTF8 'G:\Freescope\tmp\scripts\review_N1.md' |
    & $CX exec --skip-git-repo-check `
        -C 'G:\Freescope' `
        -s read-only `
        -m gpt-6.2-sol `
        -c 'model_reasoning_effort="high"' `
        --add-dir 'G:\dowmload\Vivado20222' `
        --add-dir 'G:\freesdr' `
        -o 'G:\Freescope\tmp\codex-out\N1_review_last.txt' `
        2>&1 | Tee-Object -FilePath 'G:\Freescope\tmp\codex-out\N1_review.log'
```

### 6.2 审核重点清单（已写入 `tmp/scripts/review_N1.md`）
1. **硬件安全红线**：确认没有任何代码路径触碰 QSPI/SD/EEPROM/eFuse/PL/AD9361，且未向 PHY `0x001CC870` 写入任何非标准扩展页寄存器。
2. **ARM Cortex-A9 中断与缓存一致性**：
   - `vectors.S` IRQ 现场保护（含 VFP/NEON 寄存器保护或禁止在 ISR 中使用浮点/NEON）、栈对齐（8 字节 AAPCS）、GIC IAR/EOIR 配对与防重入。
   - MMU 1 MiB Non-Cacheable BD 区域属性、DMA 缓冲 32 字节对齐、TX `clean` 与 RX `invalidate` 在 L1 + PL310 L2 的严格先后顺序与 `DSB`。
   - 退出 teardown 是否完整停止 GEM0 DMA、屏蔽 GIC、排空缓存并关闭 MMU/L1/L2/SCU。
3. **lwIP RAW 并发与内存安全**：
   - 严禁在 ISR 中直接调用非线程安全的 lwIP 核心 API（须采用 ISR 仅置位/入队、主循环统一 `xemacif_input` + `sys_check_timeouts` 的单上下文模型）。
   - TCP 回调（`recv`/`sent`/`err`/`poll`）中对 `pbuf_free`、粘包分片、`tcp_sndbuf` 背压、异常断开释放 PCB 的完整路径审查，杜绝泄漏与 UAF。
4. **协议鲁棒性与零分配约束**：命令解析边界检查、恶意畸形输入防御、整数溢出检查、波形帧头端序/CRC32 一致性。
5. **实板数据诚实性**：核对 `zynq/NET_BENCHMARK.md` 与原始抓包/OCM 日志是否一致，是否存在未实测即宣称通过的项。
