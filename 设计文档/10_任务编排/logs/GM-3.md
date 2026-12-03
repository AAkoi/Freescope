# GM-3 任务日志（CH32 / USB 3.0 主机栈与协议 v3）

- **分支 / Worktree**：`GM-3/usb3-host-stack`（`G:\Freescope-wt\GM-3`）
- **交付物**：
  - `ch32/docs/USB3_PROTOCOL.md`：协议 v3 TLV 扩展规范（在 `96 B` v2 头后追加 4 字节对齐 TLV，含逐通道采样率、每码电压 nV、偏置 µV、触发偏移 ps、采集子模式与可选 `TLV_HEADER_CRC32`）、`FSDX` 32 字节深存储分块导出协议（支持 10 Mpts、每块 CRC32、断点续传、滑动信用背压）、热插拔恢复与慢消费者整帧丢弃语义；
  - `ch32/docs/HARDWARE_INPUTS_NEEDED.md`：CH32H417 ↔ Zynq 物理总线/流控引脚/正式 VID/PID/USBSS 手册待确认清单（零编造寄存器值）；
  - `ch32/src/ch32_bridge.{h,c}` + `ch32/sim/ch32_bridge_tests.c`：纯 C11 零分配可移植 Bulk EP ↔ Zynq FIFO 桥接状态机（整帧防溢出丢弃、信用背压、链路错误与热插拔复位、`FSDX` 帧头编解码与流式 IEEE CRC32）；
  - `simulator/src/pc_host/wave_protocol.{hpp,cpp}`：在网口与 USB3 共享的同一解析器上新增 `v3 TLV` 编解码与前向兼容未知 Tag 跳过；
  - `simulator/src/pc_host/usb3_virtual_device.{hpp,cpp}` & `usb3_transport.{hpp,cpp}`：抽象 `IUsb3BulkBackend`（WinUSB/libusb 接入边界）+ 基于 `ch32_bridge.c` 的进程内虚拟 CH32 设备 `VirtualCh32Device`（v3 实时流、丢包/跳序号/CRC 错/热插拔/慢消费者故障注入、10 Mpts 断点续传导出 + 二进制/CSV 落盘 + 进程内回环上限基准）；保留未接硬件时的 `Unavailable` 兼容行为。

## 实测证据
- **纯 C 桥接固件单测与 ARM `-Werror`**：
  - MinGW64 C11 `-Wall -Wextra -Wpedantic -Werror` 编译通过；`ch32_bridge_tests` 全绿（`frames=6, bytes=600, overflows=1, stalls=1, resets=1`）；
  - ARM Cortex-A9 `arm-none-eabi-gcc -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror` 零警告通过。
- **核心纯度**：`python -I simulator/tools/check_core_purity.py --strict` = **0 core, 0 render violations**。
- **PC 主机完整回归（`pc_host_tests`）**：全项通过（含原有 v1/v2/SPSC/Mock/TCP/USB3 预留 + 新增 v3 TLV + 虚拟 CH32 故障注入 + 热插拔重连 + `.fsw` 录盘 + `ScopeModel::ingestExternalCapture()` + 10 Mpts 中断续传导出）：
  - **10 Mpts 断点续传实测**：`20,000,000 B`（Q8.8 10,000,000 点），4,000,000 点处注入断连后重插无缝续传，含 1 次分块 CRC 错自动重试，全量 IEEE CRC32 = `0xC3A50CF2` 逐位一致；进程内回环上限 `123.5 MiB/s`（明确标注为进程内回环上限，非实物 USB 3.0 速率）。
- **波次 2 UI 接入（持 `CORE.lock`）**：
  - `simulator/src/scope_view.hpp` + `view_diagrams.cpp` + `view_interact.cpp`：`Host Connection` 浮层 USB3 页新增 `Virtual CH32 v3` (`virtual://ch32-v3`) / `Hardware CH32` (`usb3://ch32`) 后端切换、`Export 10M (.bin/.csv)` 后台线程可续传导出按钮、`Hot-Unplug Sim` 热拔插自动恢复演练按钮与第 3 行导出/热插拔状态遥测；
  - `simulator/src/pc_host/host_controller.{hpp,cpp}` + `usb3_transport.{hpp,cpp}` + `usb3_virtual_device.{hpp,cpp}` + `simulator/src/main.cpp`：独立维护 `usb3Target_`（启动传入 `virtual://`/`usb3://` 时自动复位 TCP 默认 IP 为 `192.168.2.1`），`std::shared_ptr<ITransport>` + `joinAsyncTasks()` + 分块级 `cancelFlag` 保证切换模式/退出时毫秒级安全汇合；保留 10 Mpts 中断断点并支持 `Resume 10M` 无缝续传；`main.cpp` 注册 `std::atexit` 清理钩子确保 `SDL_QUIT` 直退时仍完整汇合并落盘；热拔插演练独立状态且运行中禁重入；
  - `render_tests` 新增 USB3 浮层绘制与点击分发验收（`SetUsb3Target` / `Usb3Export10M` / `Usb3SimulateUnplug`），`pc_host_tests` 补充虚拟后端热插拔辅助接口验证。
