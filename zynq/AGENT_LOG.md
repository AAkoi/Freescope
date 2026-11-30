# AGENT_LOG

调度记录。只记录实际执行过的操作。模型配置取自各任务日志开头的 Codex 启动信息，不是推测。

## 调度接口

| 项 | 实测值 |
|---|---|
| 调度方式 | 本机 Codex CLI 0.171.0-alpha.13.2，`codex exec` 后台进程，提示词从文件输入 |
| 模型 | `gpt-6.2-sol`（日志 `model:` 行） |
| 推理等级 | `xhigh`（日志 `reasoning effort:` 行，由 `-c model_reasoning_effort="xhigh"` 指定） |
| 沙箱 | `workspace-write`，工作目录 `G:\Freescope`。任务 C1 另外授权 `G:\freesdr` 和 `G:\dowmload\Vivado20222`（读取工具链和板卡资料） |
| 日志位置 | `tmp/codex-out/<任务>.log`，最后一条消息在 `<任务>_last.txt`（不入库） |

## 任务记录

| 任务 | 启动 | 范围 | 状态 |
|---|---|---|---|
| A | 2026-11-30 | 模拟器渲染、分辨率无关缩放、性能基准、平台层拆分、移植清单（`simulator/`） | 运行中，未验收 |
| B | 2026-11-30 | 模拟器核心逻辑：定长容器、零分配、F1–F9 功能、测试（`simulator/`） | 运行中，未验收 |
| C1 | 2026-11-30 | Zynq-7020 硬件与工具链调查、裸机工程骨架、无屏基准、JTAG 实测（`zynq/`） | 运行中，未验收 |

## 管理侧已核实的事实

- 版本管理：`G:\Freescope` 已初始化 git，作者和提交者为用户本人身份（取自 `G:\freesdr\freesdr-fw` 的本地配置），提交信息不含 AI 名称或协作者行。外部私有仓库 `AAkoi/Freescope`（visibility=private）已创建，基线提交已推送。
- 厂商手册 `MXO5_UserManual_en_15.pdf` 受版权保护且体积大，已列入 `.gitignore`，不入库。
- 工具链：Vitis 2022.2 位于 `G:\dowmload\Vivado20222\Vitis\2022.2`，含 `xsct`、`hw_server` 和 `gnu\aarch32\nt\gcc-arm-none-eabi`。OpenOCD 位于 `G:\dowmload\openocd\bin`。
- JTAG：板载 FT2232H（VID 0403 PID 6010）已被电脑枚举。Xilinx `hw_server` 没有发现目标（`targets` 为空），因为这个适配器没有 Xilinx 专用身份。用户已有的 OpenOCD D2XX 桥接流程（`G:\freesdr\freesdr-fw\scripts\check_freesdr_jtag.ps1`）扫描的结果不明，需要任务 C1 确认。
- 没有执行过任何下载、复位或写 Flash 操作。管理侧只做了只读枚举和一次 `hw_server` 启动（已关闭）。

## 待办的调度

1. 验收 A 和 B 的输出，编译、跑测试、截图，再分别提交。
2. 验收 C1 的调查文档和基线数据，再决定 C2（优化实验）和 C3（FreeRTOS 对比）的任务内容。
