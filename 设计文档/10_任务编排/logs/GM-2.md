# GM-2 任务日志（STM32 可移植固件核心 + 链路协议 v1）

- **分支 / Worktree**：`GM-2/stm32-link-core`（`G:\Freescope-wt\GM-2`）
- **交付物**：
  - `link/docs/LINK_PROTOCOL.md`：28 字节统一帧头规范（与 GM-1 `storage/fsrpc/fsrpc_proto.h` 逐字节一致，含独立 Python 黄金线序向量）、`FsLinkStreamRx` 字节流成帧与重同步、前端三态与重试退避、`FsLinkTransport` 双总线抽象；
  - `stm32/docs/HARDWARE_INPUTS_NEEDED.md`：向用户索要 HMCAD1511 / LT9211C / DAC / 触摸芯片手册及 STM32 型号与 SPI/I²C 主从关系的清单（零编造寄存器值）；
  - `link/src/link_proto.{h,c}`：纯 C11 帧编解码 + IEEE CRC32 + 零分配字节流解析/重同步器 `FsLinkStreamRx`；
  - `link/sim/link_transports.{h,c}`：SPI+IRQ 字节流故障注入仿真（`FsLinkSpiIrqSim`）与 I²C 事务仿真（`FsLinkI2cSim`）双传输实现；
  - `link/zynq/link_zynq_client.{h,c}`：纯 C11 Zynq 侧零分配客户端（指数退避重试、`send_errors/timeouts/crc_errors/total_backoff_ms` 分项统计、会话变化自动全量重同步、三态前端跟踪、KEY/KNOB/TOUCH 事件转译为 `UI:*` 命令）；
  - `stm32/src/stm32_core.{h,c}`：纯 C11 可移植核心（按键去抖/长按、4x 格雷码正交解码与速度加速、触摸事件、前端 `desired / in_flight / applied` 三态机与异步完成/超时回退、完整请求指纹幂等去重、硬件占位 HAL）；
  - `stm32/sim/gm2_sim_tests.c`：独立黄金向量比对、字节流噪声/伪魔数/截断重同步、按键/旋钮/触摸/异步前端三态/超时/幂等冲突防误命中，以及 **1,000,000 端到端线序帧故障注入压力测试**。

## 实测证据
- **主机编译**：MinGW64 GCC `-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror` 零警告通过；
- **ARM Cortex-A9 交叉编译**：Vitis `arm-none-eabi-gcc -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror` 零警告通过；
- **1,000,000 帧端到端线序故障注入测试**：覆盖丢包、发送错、噪声+伪 `"FSLK"` 前导、截断帧、CRC 翻转、STM32 复位重同步与 800,000 帧字节流滑窗恢复，0 崩溃、状态 100% 收敛。
- **波次 2 Zynq AMP 接入（持 `CORE.lock`）**：
  - 新增 `zynq/amp/cpu0/stm32_link_bridge.{hpp,cpp}`（零动态分配、`-fno-exceptions -fno-rtti`），默认运行于安全空桩模式（零硬件寄存器编造、零阻塞重试，待物理 SPI/I²C 引脚定稿后注入真实 `FsLinkTransport`）；
  - 接入 `zynq/amp/cpu0/amp_cpu0_main.cpp` 主循环（每帧有界排空最多 4 条事件 + 4 通道前端脏检查同步）、`applyCommand()` 与 `zynq/net/scope_server.c`（透传 `LINK:STAT?` / `LINK:PING` / `LINK:RESYNC` 与 `UI:KEY` / `UI:TOUCH`）；
  - 新增 `zynq/amp/tests/amp_link_tests.cpp` 挂入 `amp_ipc_tests`：覆盖空桩安全、SPI+IRQ 端到端异步三态前端确认、按键/旋钮/触摸直驱 `ScopeModel`、STM32 异常复位自动全量重同步以及 I²C 双总线可移植性。
