# GP-3 Phase A 工程质量基线

- 日期：2026-12-03
- 工作树：`G:\Freescope-wt\GP-3`，分支 `GP-3/eng-baseline`，基线 `b76e9c4`
- 状态：本地主机与 ARM 构建门禁通过，独立交叉审核 PASS（0 Blocker / 0 High / 0 Medium / 1 Low），已合入 `main`。GitHub 托管运行和缓存恢复随推送触发验证。

## 回归实测

在该工作树根目录运行 `powershell -ExecutionPolicy Bypass -File tools\verify_all.ps1`，退出码 `0`。使用 Windows PowerShell 5.1、MinGW64 GCC 14.1.0、Python 3.11、NumPy 2.0.0、SciPy 1.14.0 和 Vitis 2022.2。下表取自 `build-verify/run-phase-a.log`，保留命令报告的精度。整次运行使用已配置的 CMake 构建目录，`model_tests` 和 `render_tests` 均从源码重新编译。

| 检查 | 状态 | 耗时 |
| --- | --- | ---: |
| Core purity | PASS | 0.21 s |
| DSP purity | PASS | 0.13 s |
| DSP verify (All) | PASS | 19.02 s |
| IEEE 181 and spectrum golden checks | PASS | 11.46 s |
| `model_tests` | PASS | 10.55 s |
| `render_tests` | PASS | 1.07 s |
| `pc_host_tests` | PASS | 2.14 s |
| `net_proto_tests` | PASS | 0.48 s |
| `amp_ipc_tests` and `deep_memory_tests` | PASS | 0.82 s |
| AMP ARM build (`-Werror`) | PASS | 4.26 s |
| **总计** | **10 PASS / 0 FAIL / 0 SKIP** | **50.19 s** |

- DSP 9 组主机测试通过，0 堆分配，10 个 ARM 对象编译通过。核心与渲染 0 违规，DSP 23 个源文件 0 违规。
- NumPy/SciPy 重新生成 15 组黄金向量，IEEE 181 与频谱共 `163/163` 项通过，0 失败。`sizeof(ScopeModel)` 实测 `64,592 B`（本次 MinGW64 主机编译）。
- 首轮使用空构建目录下载 SDL2/LVGL，并构建全部 AMP ARM 目标。该轮黄金测试选中了缺少 NumPy 的 MinGW Python，外层重定向还导致退出码误判。修正为在修改 PATH 前选定 Python，并在最终运行中直接捕获子进程输出和退出码。另一次测试确认失败门禁返回 `1`。
- 在 Windows 本地设置 `GITHUB_ACTIONS=true`、使用现有 `_deps` 源码和 `-WithArm:$false` 验证主机分支，结果 9 PASS / 0 FAIL / 1 SKIP，总计 `35.89 s`。补充用 Cygwin GCC 13.4.0 验证 DSP 主机测试的 POSIX 分配路径，9 组通过且 0 堆分配。CI 工作流通过 `actionlint` 检查。
- ARM 工作仅生成镜像和清单。Sprint 4/8 实板指标取自既有验收归档。[三端变更记录](../../04_UI设计/三端UI修改表.md#三变更记录) · [AMP 基准](../../../zynq/AMP_BENCHMARK.md)

## 仓库卫生

- `zynq/system.hwh` 为受跟踪的 AD9361 Vivado 硬件交接文件，大小 `395,173 B`，Git blob `2018be9836ed503503d10f3cc4ac660bfaa4c9fd`。工作树与基线的 blob 一致，保留跟踪状态及 Vivado 引用。[硬件调查记录](../../../zynq/HARDWARE.md)
- 检查了 `.exe`、`tmp/`、`tools/review/`、嵌套构建产物与本地内存转储的忽略规则。`tools/` 本次仅新增 `verify_all.ps1`。

## 变更文件

| 文件 | 变更 |
| --- | --- |
| `tools/verify_all.ps1` | 一键回归、逐步计时、失败退出、可选 ARM 构建 |
| `.github/workflows/ci.yml` | Ubuntu/Windows 主机门禁及 `_deps` 源码缓存 |
| `.gitignore` | 忽略构建输出、录波、备份和大转储 |
| `dsp/tools/verify.ps1` | 复用同一 DSP 门禁，支持跨平台主机编译及 Vitis 路径覆盖 |
| `dsp/tests/test_dsp.cpp` | POSIX 对齐分配及对应释放，保留原分配计数 |
| `dsp/tests/golden/verify_golden.py` | 黄金向量编译采用 `CXX` |
| `zynq/scripts/build_amp.ps1` | 接收 LVGL 源码路径，并为回归启用 ARM `-Werror` |
| `zynq/amp/arm-toolchain.cmake` | 支持从 Vitis 安装目录定位工具和 sysroot |
| `zynq/TASKS.md` | MEM-001 验收、Sprint 摘要、时基不变性与 Ref v5 |
| `设计文档/00_项目总览/项目总览.md` | 同步软件阶段、深存储、Ref v5 与待做项 |
| `设计文档/01_软件总体架构/软件总体架构.md` | 同步 AMP1 核间分工、深存储与 Web 运行基线 |
| `设计文档/03_功能设计/示波器功能需求.md` | 更新 §3.4 触发和 §3.5 七窗 FFT、Math |
| `设计文档/09_软件验证/软件验证计划.md` | 补 Sprint 验收证据、黄金向量和回归命令 |
| `设计文档/10_任务编排/logs/GP-3.md` | 实测结果、仓库卫生检查与交叉审核交接 |

## GP-3 Phase B 大文件拆分与等价性验收

基线为 `0afcdf9`。以下为工作树文件的实际字节数。

| 文件 | 拆分前（B） | 拆分后（B） |
| --- | ---: | ---: |
| `simulator/src/scope_model.cpp` | 146,815 | 27,770 |
| `simulator/src/scope_model_acq.cpp` | — | 52,572 |
| `simulator/src/scope_model_settings.cpp` | — | 26,690 |
| `simulator/src/scope_model_ui.cpp` | — | 35,121 |
| `simulator/src/scope_model_internal.hpp` | — | 2,006 |
| `zynq/amp/cpu0/amp_cpu0_main.cpp` | 109,224 | 18,652 |
| `zynq/amp/cpu0/amp_capture.cpp` | — | 29,136 |
| `zynq/amp/cpu0/amp_scpi.cpp` | — | 25,741 |
| `zynq/amp/cpu0/amp_publish.cpp` | — | 36,898 |
| `zynq/amp/cpu0/amp_cpu0_internal.hpp` | — | 1,166 |

MinGW64 的 `sizeof(ScopeModel)` 为 **65,128 B → 65,128 B**，类定义保持原样。

两次 AMP 构建均使用 Vitis 2022.2、同一份 LVGL 源码及 `-Werror`。ELF 数值取自 `arm-none-eabi-size`。

| ELF | 拆分前 text | 拆分后 text | 拆分前 data | 拆分后 data | 拆分前 bss | 拆分后 bss |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `amp_cpu0_ui.elf` | 1,881,157 | 1,874,677 | 357,192 | 357,192 | 23,430,064 | 23,430,064 |
| `amp_cpu1_net.elf` | 188,198 | 188,198 | 22 | 22 | 3,753,116 | 3,753,116 |

- `powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify_all.ps1` 返回 0，**12/12 PASS，0 FAIL，0 SKIP**。含 ARM `-Werror` 构建、IEEE 181 与频谱黄金向量 163/163 通过，核心和渲染纯度各 0 违规。运行使用本地缓存的 SDL2 和 LVGL 源码。
- `build-verify/simulator` 中的 `freescope_simulator` 编译及链接通过。CPU1 ELF 与 BIN 分别与基线逐字节一致。
- C4 主机参考的三阶段 CRC32 与基线一致（`7bb18cc1`、`2ec00cbe`、`f4784099`），导出的帧缓冲逐字节一致，各阶段堆分配计数均为 0。
- Zynq-7020 实板回归（纯易失 PS RAM，`BOOT_MODE=0x00000000`，归档 `20261203-183225`，`tools/hw/regress.py --repeats 1`）：**PASS**。ICMP `50/50`，HTTP gzip `23,299 B`，CPU0 UI `91 FPS`（mean `10,926 us` / p95 `11,576 us`），并发压力最小 UI `131 FPS`，WS `56.9 FPS`（`160` 帧 / `0` 序列间隙），TCP 并发 `553.48 Mbps`，lwIP 内存高水位 `6,432 B`，硬件错误 `0`，稳态堆分配 `0`，双核停机 `PASS`（`cpu0_parked=1, cpu1_parked=1, L2=0, TXGO=0, cpu1_state=3, cpu1_error_code=0`）。
- 独立交叉审核 **PASS**（0 Blocker / 0 High / 0 Medium / 1 Low，`LOGIC_CONTRACT.md` 锚点已修正）。
