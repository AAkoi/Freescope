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
