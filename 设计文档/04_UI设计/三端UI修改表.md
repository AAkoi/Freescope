# Freescope 三端 UI 问题审查与修改表

**维护时间**：2026-12-02
**覆盖三端**：
- **PC 端**：桌面模拟器 / PC 上位机（`simulator/`，LVGL 9.3 + SDL2）
- **Zynq 本机端**：Zynq-7020 本机屏（`zynq/c4/`、`zynq/amp/cpu0/`，复用 `simulator/src/` 共享 `ScopeModel`/`ScopeView` 核 + RGB565 直写）
- **Web 端**：Zynq 内置浏览器波形端（当前存在两套：`zynq/net/web/index.html` 与 `zynq/amp/web/index.html`）

> 说明：PC 端与 Zynq 本机端共用 `simulator/src/` 中的 `ScopeModel` / `ScopeView` / `view_*` 源码，因此标记为「共享核」的修复落地后，PC 端立即生效，Zynq 本机端重新编译即可同步获得（需保持 `check_core_purity.py --strict` 零违规及 `sizeof(ScopeModel) < 64 KiB`）。

---

## 状态图例

- `待修`：已定位根因，尚未修改
- `进行中`：正在实施修改
- `已修待验`：代码已改，待自测/视觉回归确认
- `已验收`：代码与截图/单测均已验收通过
- `N/A`：该端不涉及此项

---

## 一、本次重点问题审查结论（对应反馈图 1 / 图 2）

1. **图 1（`Acquisition mode` 等类似模式切换）不是下拉框**：
   - `view_dialog.cpp:166-171` 给 `TileKind::Dropdown` 画了向下箭头，但点击事件（`view_dialog.cpp:255`、`scope_dialog.cpp:333-335`）直接按 `steps = 1` **盲目循环跳到下一项**，没有任何下拉选项弹层。
   - 全系统共 **16 处** `TileKind::Dropdown` 受影响（其中 `Measurement -> Type` 有 12 项，选错需连点 11 次）。
2. **图 2（`Measurement` 对话框）添加了测量项无法在原地删除**：
   - `scope_dialog.cpp:219-230` 只有 `Add measurement` 按钮，既无单条删除（`×`）也无 `Clear all` 按钮；下方已添加项以只读灰字卡片渲染，**上限仅显示前 4 条**（实际容量 8 条，第 5–8 条不可见），且**未显示通道名**（只写 `Frequency`，分不清 C1/C2）。
   - 当前唯一删除入口藏在左上角全局工具栏 `Delete`（`scope_model.cpp:1731-1757`），且为盲目 LIFO 弹栈（可能误删光标/频谱，且存在 `analysis` 与 `measurementResults` 索引错位风险）。
3. **图 2 下方及底部结果表数据不对 / 混乱（共 5 处复合 Bug）**：
   - **双套测量系统打架 + 结果表排版挤爆**：点工具栏 `Measure` 自动插入旧版固定 4 项（`C1 f / Vpp / RMS / Mean`），对话框点 `Add measurement` 又插入新版 `measurementResults`，且每条新版测量一口气塞进 **6 个超长格子**（`C1 Frequency current/mean/min/max/stddev/count`）到同一行里：`Text24`（24 字节）截断标签、渲染只给标签 `90 px` 宽度导致折行溢出、超出 `x > 1900` 直接静默裁掉，且右侧打开菜单时直接遮挡结果表右半边。
   - **`Measure` / `Statistics` 两个页签是假的**：`view_diagrams.cpp:368-395` 绘制并切换了 `statisticsTab_`，但渲染 `table.cells` 时**根本没有根据 `statisticsTab_` 区分瞬时值与统计值**，两页完全一样。
   - **刚添加 / STOP 状态 / 联机实测时数值卡死或显示 `Invalid`**：`addMeasurementItem()`（`scope_model.cpp:1432-1446`）未立即调用 `updateMeasurementStatistics()`；且 `ingestExternalCapture()`（`scope_model.cpp:701-705`）只自增 `waveformRevision_` 不自增 `revision_`，导致联机收波时**对话框和结果表中的测量值完全冻结不刷新**。
   - **多类测量公式本身算错 / 联机读假波形**：
     - `Maximum` / `Minimum` 用 `mean ± Vpp/2` 计算（`scope_model.cpp:756-757`），对非对称波（如默认 C3 脉冲波高 `+250 mV`、低 `-62.5 mV`）算出错误结果 `+162.5 mV / -150 mV`；
     - `Amplitude` 误算为 `Vpp * 0.5`（半峰峰值）；
     - `RiseTime` / `FallTime` / `DutyCycle` / `PulseWidth` 全是硬编码启发式公式，**联机实测模式竟然也读仿真 `channels()[ch].waveform` 假算**，完全未基于真实采样计算；
     - `Invert`（反相）、`Offset`（偏移）和 `Probe Attenuation`（1X/10X/100X/1000X）均未参与测量计算；
     - Math `Add`/`Subtract` 忽略相位，把峰峰值简单相加（`C1 - C1` 竟算出 `2*Vpp`）。
   - **Web 端测量与缩放也有缺陷**：`zynq/net/web/index.html:111-119` 极值初值写 `127/-128`（与伏特混用）且频率未插值；`zynq/amp/web/index.html:23,43-44` 的 `#results` 测量区完全是空壳、`applyState` 通道复选框索引错位 1 格、波形未按每通道档位/偏移缩放。

---

## 二、三端 UI 修改总表

### P0 — 交互阻断 / 数据错误（最高优先级）

| 编号 | 模块 | 问题描述与源码定位 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 | 验收标准 |
| --- | --- | --- | :---: | :---: | :---: | --- | --- |
| **UI-001** | 对话框下拉控件（图1） | 所有 20 处 `TileKind::Dropdown` 点击只做顺序循环，不弹出下拉菜单（`view_dialog.cpp:166,255`；`scope_dialog.cpp:333`） | 已验收 | 已验收（共享核+实机） | 已验收（离散下拉） | 在 `ScopeModel` 新增零分配 `dropdownOptions()` / `selectDropdownOption()`，在 `view_dialog.cpp` 实现浮层下拉菜单（`<=6` 项单列、`>6` 项 2 列网格、自动防底边溢出、点击外侧/ESC 关闭），保留滚轮步进；Web 端补齐通道档位/耦合/探头/时基/触发源/触发沿离散下拉 | 点击任意带 `▼` 控件弹出下拉菜单并一步直选目标项，含 Acquisition mode 与 12 项 Measurement Type |
| **UI-002** | 测量管理与删除（图2） | Measurement 对话框无删除/清空入口、最多只显示 4/8 项、不显示通道名；全局 `Delete` 只能 LIFO 弹栈且存在索引错位（`scope_dialog.cpp:219-230`；`scope_model.cpp:1443,1731-1757`） | 已验收 | 已验收（共享核+实机） | 已验收（`UI:MEAS OFF` 防误删游标） | 1. Measurement 对话框补齐 `Clear all` 按钮（支持清空配置项与工具栏旧项），全部 8 条配置项均显示 `C1/C2/C3/C4/M1 + 类型` 标题与右侧独立 `×` 删除按钮；<br>2. `ScopeModel` 新增 `removeMeasurementItem(idx)` / `clearMeasurementItems()` 并修复 `deleteAnalysis()` 索引同步；AMP `UI:MEAS OFF` 改直调 `clearMeasurementItems()` 彻底消除 LIFO 误删游标风险 | 对话框可清晰看到全部已加测量（含通道名），支持单条精确删除与一键清空；Web 关闭 Measure 不误删光标 |
| **UI-003** | 底部结果表排版与页签 | `Measure` / `Statistics` 页签未做数据分流（`view_diagrams.cpp:368-395`）；每条测量塞 6 个超长 cell、`Text24` 截断、标签宽仅 `90 px` 折行重叠、超出 7 格被裁、菜单打开时遮挡结果表（`scope_model.cpp:1148-1226`） | 已验收 | 已验收（共享核+实机） | 已验收（双页签+Reset+STOP暂停） | 1. `Measure` 页签仅显示紧凑 2 行瞬时值，`Statistics` 页签显示 7 列统计表（`Item / Current / Mean / Min / Max / StdDev / Count`），切页签立即失效刷新（修复 STOP 下切页冻结）；<br>2. 菜单展开时自动收缩至 `kDialogArea.x1` 左侧避免遮挡；<br>3. `amp/web/index.html` 补齐 `#results` 双页签、STOP 暂停累加与 `Reset` 清零 | 切换 `Measure` 与 `Statistics` 内容明确区分；零重叠、零截断、不被菜单遮挡 |
| **UI-004** | 测量数值准确度与实时刷新 | 1. `addMeasurementItem()` 未立即计算（STOP 下显示 `Invalid`）；<br>2. `ingestExternalCapture()` 未刷新结果表/对话框缓存，联机数值冻结；<br>3. `Max`/`Min` 用 `mean±Vpp/2` 算错非对称波；`Amplitude` 算成半峰峰；`Rise/Fall/Duty/PulseWidth` 在联机时仍读仿真公式；忽略 `Invert`/`Offset`/`ProbeRatio`；Math `Add`/`Sub` 忽略相位（`scope_model.cpp:626-772,857,1432`） | 已验收 | 已验收（1Hz直写刷新+实机） | 已验收（`net/web` 与 `amp/web` 均修复） | 1. 添加测量后立即计算首帧值，Zynq `directWaveformMode_` 补齐 1 Hz 结果表刷新；<br>2. `analyzeSampledSeries` 分析窗口扩容至 4096 点（`stride=1`）+ 跨多边沿平均（32 ns PWM 上升/下降时间误差从 `+16.7%` 降至 `0.004%`）；<br>3. 全链路统一 `Coupling::GND`/`AC`、`Invert`、`1X/10X/100X/1000X` 探头倍率（含触发限幅/拖拽/对话框/M1 卡）；`net/web` 修复 `Infinity/-Infinity` 极值初值与迟滞插值测频 | C3 脉冲波 `Max=+250 mV, Min=-62.5 mV, Duty=22%`；PWM 32 ns 边沿误差 `<0.01%`；`C1-C1` 峰峰值 `0 mV`；40+ 项算法回归全 0 失败 |
| **UI-005** | Cursor 对话框控件重叠 | `CursorTrack`、`CursorTrackSource` 与 `info("Delta", ..., row=3, span=2)` 全部排在 `row = 3`，`Delta` 卡片直接覆盖前两项控件（`scope_dialog.cpp:238-243`） | 已验收 | 已验收（共享核+实机） | N/A | 将 `Delta` 移至 `row = 4`（跨 2 列），并在 `model_tests.cpp` 加入全 10 页 tile 碰撞检测断言 | Cursor 页所有 8 个控件零重叠，单测全页几何体检通过 |
| **UI-006** | Zynq 本机直写波形穿透菜单 | `Rgb565WaveformRenderer::drawCurrent()` 直接向 framebuffer 写像素，未裁剪菜单、对话框、通知浮层、Toast、结果表与 Zoom 窗格（`zynq/c4/rgb565_waveform.cpp:119-212`） | N/A | 已验收（实机DDR复核） | N/A | 在直写循环中按 `ScopeView` 提供的 6 类前景浮层矩形（菜单、Zoom 底部 30% 放大窗、Spectrum 频谱窗、Toast、通知弹窗、虚拟键盘）精确裁剪像素区间，零额外堆分配 | Zynq 本机端打开任意菜单、Zoom、频谱、Toast、通知或键盘时，实时波形零穿透覆盖前景 UI |

---

### P1 — 功能残缺 / 伪交互 / 三端不一致

| 编号 | 模块 | 问题描述与源码定位 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 | 验收标准 |
| --- | --- | --- | :---: | :---: | :---: | --- | --- |
| **UI-007** | 导航栏 `Math` 图标折行 | `ui_icons_nav.cpp` 绘制 `f(x)` 宽度不足导致渲染成两行 `f(x` / `)`（已在截图复现） | 已验收 | 已验收（共享核+实机） | N/A | 加宽 `f(x)` 绘制盒宽至 `44 px`，确保单行居中 | 导航栏 `Math` 图标单行清晰无折行 |
| **UI-008** | 数值块虚拟键盘直输 | 屏上虚拟键盘目前仅支持 `TileKind::Text`，不支持 `TileKind::Value`（`view_keyboard.cpp:202-206`；`view_dialog.cpp:239-252`），无法直接键入电压/时间数值 | 已验收 | 已验收（共享核+实机） | N/A（原生 input） | 点击任意 `TileKind::Value` 弹出紧凑 MXO5 数字+SI 单位小键盘（`540×264`：`0–9/./+/-`、`Bksp/Clear/Cancel/Enter` 与动态单位键 `V/mV/µV`、`s/ms/µs/ns`、`MHz/kHz/Hz`、`div`、`%`、`Apply`），提交后自动同步 `scaleIndex` / `zoomSecondsPerDivision` / 历史环索引并按范围校验 | 触发电平、档位、时基、偏移、脉宽、延迟、光标、历史帧等所有数值项均可一键直输且与滚轮/步进状态一致 |
| **UI-009** | 状态头快捷跳转 | 状态头仅 `Info` 可点，点击 `Trigger` / `Horizontal` / `Acquisition` 区域无响应（`view_status.cpp:49-58`） | 已验收 | 已验收（共享核+实机） | 已验收（点击跳转对应区） | 为状态头 3 个业务格添加点击热区，一键打开并切换至对应菜单页 | 点击状态头 `Trigger` / `Horizontal` / `Acquisition` 直达对应设置页 |
| **UI-010** | 通道卡快捷关闭与 `Ref` 键 | 信号栏通道卡右上角 `-` 符号无独立热区；点击 `Ref` 激活键错跳到 `Vertical` 页且无参考波形功能（`view_signalbar.cpp:52,164-175`） | 已验收（`-`/M1卡 44px 关闭 + `Ref` 路由至 Save/Recall） | 已验收（共享核） | 已验收（`Ref` 含 `refMask` 快照） | 1. 通道卡与 `M1` 卡右上角 `-` 均绑定 44×44 px 快速关闭（且修正 `M1` 卡为青绿色/拖拽幽灵为 `"M1"`）；<br>2. Native `Ref` 路由至 `Save/Recall` 并提示 Toast；Web 端实现真实 `refMask` 参考波形冻结叠加 | 点击通道卡/M1 `-` 可关闭对应通道；Web `Ref` 冻结显示无串槽 |
| **UI-011** | 条件禁用控件状态与 Settings 精简 | `Acquisition -> Average count` 在非 Average 模式下仍可点；`Trigger -> Pulse condition / Pulse width` 在 Edge 模式下仍可点；`Settings` 存在死控件 `Display mode`/`Language` 与重复项 `Brightness`/`Backlight`（`scope_dialog.cpp:197-218,259-280`） | 已验收（全条件禁用 + Settings 精简至 5 项实控） | 已验收（共享核） | 已验收（动态同步） | 已动态置灰全部无关参数，并彻底移除 `Settings` 页全部死控件与重复项（保留 5 项实控：`Waveform intensity`/`Persistence`/`Grid intensity`/`Trace style`/`Clear persistence`），滑块拖拽接入 Undo 合并 | 非对应模式下无关参数灰显不可误调；Settings 无死控件/重复项 |
| **UI-012** | 对话框/导航栏/工具栏假控件 | 对话框顶栏滑动条与 `?` Help（`view_dialog.cpp:63-65`）、导航栏 `Search` 与 `Power`（`view_nav.cpp:42,70`）、工具栏 `Annotate` 与齿轮下 `Chevron`（`view_toolbar.cpp:22,97`）均无交互 | 已验收 | 已验收（共享核+实机） | 已清理 | 1. 工具栏死 `Annotate` 替换为 **`AutoSet`**，齿轮下死 `Chevron` 替换为 **`Single`**（武装态蓝亮）；<br>2. 对话框顶栏滑块实时调节全浮层透明度（`65%–100%` 含标签条/侧栏/瓦片），`?` 弹出当前页上下文帮助 Toast；<br>3. 导航栏 `Search` 弹出菜单页跳转检索键盘，`Power` 绑定待机/恢复并提示 Toast | 界面所有可见控件均有真实操作与即时反馈，零死控件 |
| **UI-013** | AMP CPU0 命令接线错误 | `zynq/amp/cpu0/amp_cpu0_main.cpp:93-96` 将 `TRIG:SOUR` 错映为 `SelectChannel`，且未处理 `UI:MEAS`/`UI:ZOOM`/`UI:CURSOR`/`UI:ARR` | N/A | 已验收（实机全项PASS） | 已验收（实机全项PASS） | 补齐 `setTriggerSource()`、`CHx:COUP/INV/PROBE`、探头倍率联动 `SCALE/OFFSET`、真实 Q16 时基切片、全套 `UI:*` 命令、`TRIG:EDGE BOTH`、`ACQ:MODE SINGLE→RUN` 恢复 Auto 模式及 `WAVES:BENCH` 实机基准 | Web/TCP 全套指令与状态回显 100% 一致，实机验证全 PASS |
| **UI-014** | Web 端双版本割裂与三端一致升级 | `zynq/net/web/index.html` 与 `zynq/amp/web/index.html` 样式、配色（`#F4D834` vs `#FFEB00`）、网格及功能分裂；旧版 `amp` Web 缺少原生 MXO5 顶栏/状态头/10 页设置对话框/右侧导航栏/通道卡拖拽分屏叠加等三端一致交互 | N/A | 已验收（CPU0 零分配 `ui_json` 视图模型 + `UI:*` 全指令路由） | 已验收（1:1 原生 MXO5 Web UI，`16,179 B` gzip 实机 0 错） | 建立 `FreescopeAmpIpc` 无锁 seqlock `ui_json`（`12 KiB`）共享通道与 CPU1 WebSocket 零拷贝增量推送，将 `amp/web/index.html` 全面重构为**模型驱动的 1:1 原生 MXO5 界面**：完整复刻 12 键工具栏（Undo/Redo/Measure/Zoom/AutoSet/Spectrum/Delete/Cursor/Run/Preset/Settings/Single）、6 格状态头、通知铃铛、Diagram Set 标签、10 页双列对话框+右侧导航栏（透明度滑块/`?`帮助/通道Tab/离散下拉/MXO5 数字+SI 小键盘/Search/Standby）、结果表双页签分页，以及全套原生鼠标/滚轮/拖拽/热键（滚轮缩放时基与垂直档位、拖拽平移与偏置、右边缘 `T` 触发标直拖、`X1/X2`/`Y1/Y2` 与 Zoom 选区直拖、窗格分割线拖拽、**通道卡拖放 Overlay/四向分屏**、DOM 分区差异缓存与点击防吞） | 实机浏览器 `1440×900` 与 Zynq 本机屏像素级/文案级 1:1 一致，全套鼠标与交互零报错通过，gzip 体积 `16,179 B < 16 KiB` |

---

### P2 — 体验打磨与一致性增强

| 编号 | 模块 | 问题描述与源码定位 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 | 验收标准 |
| --- | --- | --- | :---: | :---: | :---: | --- | --- |
| **UI-015** | 通道配色三端统一 | `scope_model.cpp:186-193` 中 CH4 颜色为 `{57,195,225}`（青色），但 `ui_theme.hpp` 渲染用 `#8A94FF`（淡紫）；`net/web` 用 `#F4D834/#3FDA71/#FF8B34/#39C3E1`，`amp/web` 用 `#FFEB00/#30F030/#FF6A00/#8A94FF` | 已验收 | 已验收（实机DDR复核） | 已验收（双Web对齐） | 以 `simulator/DESIGN.md` 与 `ui_theme.hpp` 为唯一配色基准，统一 `scope_model.cpp`（CH1–CH4）与 `amp/web` / `net/web` CSS 变量 | 三端 C1–C4 颜色 `#FFEB00/#30F030/#FF6A00/#8A94FF` 完全一致 |
| **UI-016** | PC 上位机联机控制面板 | 当前 PC 端仅在标签条右上角提供 SIM/Live 切换与 REC 按钮，缺少在 UI 内修改目标 IP/端口/FPS/深度及切换 `Sim / Mock / Tcp / Usb3` 的弹窗 | 已验收（`Host Connection` 浮层 + 实机三端联调） | N/A | N/A | 点击右上角状态胶囊弹出 MXO5 风格 `Host Connection` 连接浮层（一键切 `Sim / Mock / TCP / USB3`、虚拟键盘直改目标 IP + 快捷预设 `192.168.2.1/127.0.0.1`、实时 `*IDN?`/FPS/吞吐/丢帧遥测、`Reconnect` / `Fallback Sim` / `Record .fsw`，支持 ESC 与外侧点击关闭） | 无需命令行参数即可在 PC 界面完成板卡 IP 配置、模式切换、重连与 `.fsw` 录波 |
| **UI-017** | 菜单页自动几何体检单测 | 缺乏自动化回归检测对话框 tile 重叠、出界、Dropdown 选项完整性与结果表刷新 | 已验收 | 已验收（共享核） | 已验收（实机自动断言） | 已在 `model_tests.cpp` 新增 `testUiAuditRegressions()` 并补建 40+ 项多波形算法精度审计脚本与 Zynq 实机 SCPI/浏览器验证套件 | CI / 本地单测与实机脚本自动拦截重叠、截断与算错 |

---

### 算法正确性专项审查（ALG）

| 编号 | 模块 | 问题描述与源码定位 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 | 验收标准 |
| --- | --- | --- | :---: | :---: | :---: | --- | --- |
| **ALG-001** | FFT 与频谱显示 | 1. `core_fft.cpp:74` 写死采样 `mathSourceA()`，但 `view_traces.cpp:276` 用 `selectedChannelIndex()` 颜色绘制（选中 C2/C3 时色与数据不符）；<br>2. `core_fft.cpp:80-86` DC 分量（`bin == 0`）与 Nyquist bin（`kFftSize/2`）误除 `sqrt(2)`；<br>3. `view_traces.cpp:229,268-289` 忽略 `spectrumSpanHz()`，硬编码只画前 256 bin 且无横轴频率刻度 | 已验收 | 已验收（共享核+实机） | 已验收（Hann 256pt RMS dBV + 频率刻度） | 1. `bin == 0` 与 `bin == N/2` 按非共轭幅值计算 dBV，不再除 `sqrt(2)`；<br>2. Spectrum 窗按选中通道采样（Math FFT 仍用 `mathSourceA`）；<br>3. `drawSpectrumPane` 按 `spectrumSpanHz()` 动态计算显示 bin 上限；Web 端补齐 Hann 256pt RMS dBV 频谱与频率范围标注 | 0.5 V DC 对应 `-6.0206 dBV`；1 MHz 0.5 Vpk 正弦对应 `-9.031 dBV`（误差 `<0.001 dB`）；三端 FFT 口径一致 |
| **ALG-002** | Math 波形、Zoom、Y 光标与数字荧光余晖 | 1. `view_traces.cpp:89` 只循环 `0..kChannelCount-1`，**Math 通道 `M1` 从未绘制**（分图全黑）；<br>2. `view_diagrams.cpp:200` 与 `view_traces.cpp:210` 两处重复画 Zoom 选区框；<br>3. `view_traces.cpp:201` 只画了 `X1/X2` 竖光标线，未画 `Y1/Y2` 水平光标线；<br>4. 0V 虚线错用堆叠标签 Y 坐标且 Zoom 捕获全区拖拽劫持光标；<br>5. `Dots` 与 `Persistence` (`Short`/`Infinite`) 仅存配置未落地真实渲染 | 已验收（含真数字荧光余晖 + `Dots`） | 已验收（64 级 NEON 数字荧光 + `Dots` 210 FPS 实机） | 已验收（Volts Math + Zoom 5× + DPO 余晖 + `Dots`） | 1. 补齐 `M1` 波形绘制、删除重复 Zoom 框、补绘 `Y1/Y2` 水平光标线；<br>2. 修正 0V 虚线按真实 `trueY` 绘制并移除 Zoom 全区拖拽劫持；<br>3. 三端统一实现真数字荧光余晖（热核白亮渐变、`Off/Short/Infinite`、`Clear persistence`、STOP 冻结、仅轴/档位变更清屏）与离散 `Dots` 模式 | 开启 `Math` 可见真实 `M1` 运算波形；三端数字荧光余晖与 `Dots` 视觉一致、菜单/频谱/Zoom 零穿透 |
| **ALG-003** | 触发范围、反相与联机 AutoSet | 1. `scope_dialog.cpp:427` 触发电平硬编码钳位 `[-2.0, 2.0] V`，大档位/10X 探头无法调高电平；<br>2. `view_interact.cpp:219` 触发电平拖拽未乘 `invert` 与 `probe`；<br>3. `scope_model.cpp:1536,1553` `autoset()` 直接读仿真参数 | 已验收 | 已验收（共享核+实机10X 3V触发PASS） | 已验收（含 `Both ⇅`） | 1. 触发电平限幅、步进、拖拽与模拟交叉全链路乘以 `probeRatioScale`（`±max(2V, 5×vdiv)×probe`）与 `invert`；<br>2. `autoset()` 在 `externalCaptureActive_` 时读取实测频率与探头缩放后峰峰值 | `10X` 探头实机设置 `TRIG:LEVEL 3000 mV` 通过不钳位；反相拖拽方向正确；联机 AutoSet 正常收敛 |
| **ALG-004** | 波形毛刺消除、16-bit 精密传输与 C4 纵轴对称 | 1. `capture_pipeline.cpp` 存在未校准 4 核 `0.28 LSB` 失配锯齿与 `0.35 LSB` 噪点且用 `Force` 未触发锁相；`amp_cpu0_main.cpp` 与 `rgb565_waveform.cpp` 放大时基采用最近邻抽点且 Web 经 `int8`（`±125`，25 级/格）二次量化产生明显锯齿毛刺；<br>2. `scope_model.cpp:200` 将 `CH4` 默认 `offsetDivisions` 写死为 `-1.35`（纵轴 `+1.27 V ~ -730 mV` 不对称）且通道卡未反映垂直位置偏移 | 已验收（CH4 对称 + 偏置显示 + Zero offset 同步清零） | 已验收（校准管线 + 自动触发锁相 + Q16 线性插值 + HighRes） | 已验收（`sample_format=1` 16-bit `±25000` 传输 + HighRes/Average/PeakDetect + 圆角抗锯齿） | 1. `scope_model.cpp` 将 `CH4` 默认 `offsetDivisions` 归零，垂直拖动后通道卡实时显示 `Pos ±X.XX div`，`Zero offset` 同时清零 `offsetVolts` 与 `offsetDivisions`；<br>2. `capture_pipeline.cpp` 校准 4 核残差并启用 `Auto` 触发锁相与 3-tap Q8 连续重构；<br>3. `rgb565_waveform.cpp` 与 `amp_cpu0_main.cpp` 实现 Q16 线性插值、9-tap `High Res` 低通、`Peak Detect` 包络及多帧 `Average`；WebSocket 升级 `int16`（5000 级/格，200× 垂直精度） | C1–C4 默认纵轴完全对称（`±5 div`）；三端波形平滑无锯齿毛刺，`High Res`/`Average` 实时生效 |
| **MEM-001** | DDR3 深存储与慢时基动态抽稀 | 原 `kCapturePoints = 4096`（`250 MS/s` 总时长仅 `16.384 µs`），时基慢于 `2 µs/div` 时触发点两侧 `±8.192 µs` 之外无采样数据变为平线 | 已验收（`Auto/4k/64k/1M/10M` + v2 持久化） | 已验收（Zynq 双 Bank 192 MiB DDR3 + L1/L2/L3 金字塔实机） | 已验收（`ACQ:MDEPTH` + `WS:ZOOM ON` `FSZM` 原始 DDR3 缩放） | 在 Zynq 512 MiB DDR3 开辟双缓冲深存储池（Bank A `0x12000000` / Bank B `0x18000000`，各 96 MiB，`cpu0_linker.ld` 显式保留 `deep_mem`），支持 `Auto / 4 kpts / 64 kpts / 1 Mpts / 10 Mpts` 随时基联动降频（`500 ms/div + 10 Mpts = 2 MSa/s` 全屏 5.0 s 连续无截断）；非阻塞分块采集 + 在线 L1/L2/L3 Min/Max 金字塔与全速无混叠统计；STOP 冻结、SINGLE 精确提交、`ACQ:MDEPTH` SCPI 与按需 `WS:ZOOM ON` 原始 DDR3 缩放流 | `500 ms/div` 全屏波形连续无平线，10 Mpts 分块采集期间 UI `65–69 FPS`，缩放无丢毛刺，测量不变形，实机 `0 hw_err / 0 steady_heap_allocs` |

---

### 操作习惯与人机工程专项审查（ERG）

| 编号 | 模块 | 问题描述与源码定位 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 | 验收标准 |
| --- | --- | --- | :---: | :---: | :---: | --- | --- |
| **ERG-001** | 通道卡选中 vs 弹窗冲突 | `view_signalbar.cpp:153-159` 单击未选中通道卡直接弹出右侧大菜单挡住半屏波形，违背示波器“单击切换活动通道、再点打开该通道菜单”的操作习惯 | 已验收 | 已验收（共享核+实机） | 已验收（amp 页一致） | 单击未选中通道卡仅切换选中通道（若 Vertical 菜单已开则切换该通道 Tab）；再次单击已选中通道卡才弹出 Vertical 菜单 | 切换 C1/C2/C3 焦点不再强弹大菜单遮挡波形 |
| **ERG-002** | 旋钮/滚轮目标不可见 | 菜单打开时滚轮调节 `activeTile_`，但对话框未高亮标识当前激活 tile，用户盲滚易误改参数 | 已验收 | 已验收（共享核+实机） | N/A | 在 `view_dialog.cpp` 为 `model_.activeTile()` 绘制蓝色左边框焦点条 | 打开对话框后一眼可见当前旋钮/滚轮绑定参数 |
| **ERG-003** | ESC 快捷关闭弹层 | 按 `ESC` 仅关闭虚拟键盘，无法依次关闭已展开的下拉框或设置菜单 | 已验收 | 已验收（共享核+实机） | 已验收（amp 页支持） | 在 `view_interact.cpp` 按 `ESC` 遵循“虚拟键盘 → 下拉框 → 通知浮层 → 菜单”层级关闭 | 键盘操作流自然顺手 |
| **ERG-004** | 数值有效数字抖动 | `scope_format.cpp:10-29` 电压默认 6 位有效数字（如 `282.843 mV`）且缺 `µV` 档，实测噪声下末位剧烈跳动难以读数 | 已验收 | 已验收（共享核+实机） | 已稳定（3 位小数） | 在 `view_diagrams.cpp` 的结果表测量渲染统一采用 4 位工程有效数字（`%.4g`）并自动切换 `µV/mV/V` 与 `ns/µs/ms/s` 档位（同时完整兼容现有 `model_tests` 格式化断言） | 实测读数稳定易读，无末位抖动 |
| **ERG-005** | 屏幕直拖 `T` 触发标与 `Y1/Y2` 光标 | 仅支持 `X1/X2` 竖光标拖拽，无法直接拖右边缘 `T` 触发电平标或 `Y1/Y2` 水平光标 | 已验收 | 已验收（共享核+实机） | 已验收（amp 页支持） | 在 `view_interact.cpp` 支持直拖右边缘 `T` 标（拖拽期间在 `view_traces.cpp` 自动显示青色水平虚线参考）及活动游标窗格内 `Y1/Y2` 水平光标直拖（与探头倍率/反相一致） | 无需打开菜单即可直接在波形区拖拽触发电平与水平游标 |
| **ERG-006** | `Statistics` 多于 2 行分页浏览 | 底部结果表仅能容纳 2 行统计项，添加 3–8 项测量时后续统计行不可见 | 已验收 | 已验收（共享核+实机） | N/A（滚动表格） | 在 `view_diagrams.cpp` 与 `view_interact.cpp` 的 `Statistics` 页签条新增 `< 1/N >` 分页按钮，自动按总条目计算页数并即时切换 | 3–8 项测量的完整统计信息均可翻页查看 |
| **ERG-007** | 慢扫描时基扩展与 PC 快捷键 | 原 18 档时基最慢仅 `10 ms/div`（无法观测 50 Hz 交流/低速串口），PC 缺少常用单键热键 | 已验收 | 已验收（实机 50/500 ms/div PASS） | 已验收（23 档 + `s` 单位刻度） | 三端与设置序列化统一扩展至 **23 档**（`20 ns/div .. 500 ms/div`），Web `fmtT()` 补齐 `s` 级刻度；PC 新增 `Space`（Run/Stop）、`A`（AutoSet）、`S`（Single）、`M`（Measure）、`Z`（Zoom）、`C`（Cursor）、`1–4`（选通道）、`←/→`（时基）、`↑/↓`（垂直档位） | 三端 23 档时基同步一致，实机 `TIM:SCALE 500000000` PASS，桌面快捷键响应顺手 |

---

## 三、变更记录

| 日期 | 涉及编号 | 操作摘要 | 状态 |
| --- | --- | --- | --- |
| 2026-12-01 | UI-001 ~ UI-017 | 完成 PC 端、Zynq 本机端、Web 端三端源码审查与截图复现，建立三端 UI 修改基线表 | 已建档 |
| 2026-12-01 | UI-001~005, UI-007, UI-009~011, UI-017, ALG-001~003, ERG-001~003 | 在 `simulator/` 共享核落地真下拉弹层、测量单条删除/一键清空、真实采样测量引擎与联机实时刷新、真 Measure/Statistics 分页结果表、Cursor 防重叠、Math 波形/Y 光标/FFT DC 与 Span 修正及多项操作习惯优化 | PC 端已验收 |
| 2026-12-02 | UI-001~007, UI-009~011, UI-013~015, UI-017, ALG-001~003, ERG-001~003 | 引入**实际示波器用户审核智能体**完成 3 轮迭代复审（Round 1 发现 7 项 P0 → Round 2 检出 3 项残留 P0 → Round 3 正式签发 `READY FOR RELEASE`）：补全三端配色统一、10X 探头触发/对话框/M1 一致性、4096 点多边沿精密测量（32 ns PWM 误差 `0.004%`）、FFT Nyquist RMS、Zynq 原生 6 类浮层裁剪（`UI-006`）、`UI:MEAS OFF` 防误删游标、AMP Web 完整 MXO5 操控台（`11,677 B` gzip）及 Zynq-7020 Q16 + L1 列主序位平面 `waves/s` 优化（四窗格 `109 FPS` / 3窗格+菜单 `313 FPS` / 60 Hz 多波叠加 `97,380 waves/s`），并完成 Zynq-7020 实机、实机浏览器 `1440×900` 与物理 DDR 帧缓冲三端一致核验 | 三端 P0 全验收 |
| 2026-12-02 | UI-016 | Phase A：完成工作区清理、PC 上位机联机框架（`Sim/Mock/TCP/USB3` + `.fsw` 录波 + MXO5 `Host Connection` 浮层）及 Zynq-7020 实机三端同步联调（CPU0 `144–150 FPS` + 60 FPS Web + 60 FPS PC TCP） | 三端联调已验收 |
| 2026-12-02 | UI-008, UI-012, ERG-004~007 | Phase B（P1 人机工程专项）：落地 MXO5 数字+SI 单位小键盘、清除工具栏/对话框/导航栏全部死控件（`AutoSet`/`Single`/透明度滑块/`?` 帮助 Toast/`Search`/`Standby`）、屏上直拖 `T` 触发标（含青色虚线参考）与 `Y1/Y2` 游标、`Statistics < 1/N >` 分页、4 位工程有效数字（`µV/mV/V` & `ns/µs/ms/s`）、三端 23 档时基（`20 ns/div .. 500 ms/div`）及 PC 快捷键；经 2 轮实用户 UX 审核签发 `READY FOR RELEASE` 并完成 Zynq-7020 实机验证（四窗格 `102–105.5 FPS`、`500 ms/div` PASS、`0 allocs/0 hw_err`、Web gzip `11,742 B`） | Phase B 全验收 |
| 2026-12-02 | ALG-002, UI-006, UI-013, UI-014 | Phase C（真数字荧光余晖 + 多通道 `waves/s` 深度优化）：三端统一落地 `Off / Short / Infinite` 数字荧光余晖、`Clear persistence`、离散 `Dots` 模式与 `DISP:PERS / DISP:STYLE / DISP:INT` SCPI 同步；Zynq 本机端实现静态 2.22 MiB `(ch:2\|heat:6)` 64 级热核白亮 LUT + ARMv7 NEON 2 路交错行衰减 + 全 6 类浮层裁剪（含 `Spectrum`/`Zoom`），实机四窗格 `2160×1080` 达成 `OFF+VEC 101 FPS` / `OFF+DOTS 210 FPS` / `SHORT DPO 43.4 FPS` / `INF DPO 103 FPS`（`0 allocs/0 hw_err`）；多通道 L1 分块驻留 + 32×32 DDR 分块合成 + 4 级位切片 DPO 压测刷新实机纪录（`1ch×256pt 125,400 waves/s`、`1ch×1024pt 29,520 waves/s`、`4ch×512pt Quad 10,620 4-ch waves/s`、`4ch×1024pt 4,200 waves/s`、`4ch×1024pt 4-Level DPO 2,220 waves/s`）；Web 端（gzip `12,652 B`）补齐双层离屏荧光画布、STOP 冻结守卫与实机 60 FPS 验收，经 2 轮实用户 UX 审核签发 `READY FOR RELEASE` | Phase C 全验收 |
| 2026-12-02 | ALG-001, ALG-004 | Sprint 0 & Sprint 1（IEEE 181 测量精度与实数 FFT 深度加速）：建立 15 组 NumPy/SciPy 黄金测试向量（`163/163 PASS`），统一 `ScopeModel` 与 `dsp::measure` 的 IEEE 181 直方图状态电平、分数周期 RMS/Mean 与峰值包络，实现 `N/2` 打包实数 FFT（4096 double `6.99×`、16384 float `4.25×` 提速）与 `dsp::measure` `1.49×` 提速；经过 2 轮独立算法审查清零全部 Blocker/High/Medium 缺陷 | Sprint 1 全验收 |
| 2026-12-02 | UI-010, UI-011, UI-014, ERG-001~007 | Sprint 6 / 6.1（三端 UI 美学、触控人机工程与鼠标/键盘逻辑精修）：落地连续拖拽 Undo 合并（`EditGroup`/`commitContinuous`）、单步 `Bandwidth` 联动开关及 Vertical 首页直出、Measurement 一键快加芯片（`+ Vpp & RMS` / `+ Freq / Rise / Duty`，典型任务点击步数削减 47%–59%）、Settings 去除全部死控件与重复项、三端 6 窗频谱（`Hann`/`Hamming`/`Rect`/`Blackman`/`Blackman-Harris`/`FlatTop`）与 Web 512 点真 Radix-2 FFT + 峰值/THD/ENOB、三端 `≥ 44 px` 触控目标与状态头字体层级统一、Web `1024×768` 零溢出响应式布局（结果表与菜单 0 px 贴合、双指捏合缩放时基/档位、长按/右键上下文菜单、双击归零、`?` 快捷键弹窗）及 Zoom 窗内 `X1/X2` 游标直拖；经 3 轮独立 UX 审查由 `40.0 → 85.6 → 92.9 / 100` 正式签发 `READY FOR RELEASE`（0 Blocker / 0 High），Zynq-7020 实机 `19,878 B` gzip 验证通过 | Sprint 6 全验收 |
| 2026-12-02 | UI-001~003, UI-008~014, ERG-001~007 | Web 端 1:1 原生 MXO5 模型驱动重构：新增 `amp_ipc` 无锁 seqlock `ui_json` 共享视图模型通道、`cpu0/ui_json.cpp` 零分配完整 `ScopeModel` 序列化与全套 `UI:*` 指令路由、CPU1 零拷贝 WebSocket 主动推送；重写 `zynq/amp/web/index.html`（`16,179 B < 16 KiB` gzip）实现与 PC/Zynq 本机端 1:1 一致的视觉与鼠标交互（12 键工具栏、6 格状态头、10 页双列 MXO5 对话框+右侧导航+透明度滑块+浮层下拉+数字 SI 小键盘、滚轮时基/档位/旋钮、画布平移与偏置、右缘 `T` 触发标直拖、`X1/X2`/`Y1/Y2`/Zoom/窗格分隔线拖拽、通道卡拖放 Overlay/四向分屏、结果表双页签分页、DOM 分区差异缓存与点击防吞），实机 `http://192.168.2.1/` 浏览器全项交互验收通过（`0` JS 错误、WS `47–68 FPS`、`0` 丢帧） | Web 三端一致全验收 |
| 2026-12-02 | ALG-004, MEM-001 | 波形平滑与 C4 纵轴对称专项修复：① `CH4` 默认 `offsetDivisions` 归零，通道卡同步显示 `Pos ±X.XX div`，`Zero offset` 同时清零位置与偏置；② `capture_pipeline.cpp` 校准 4 核失配并切 `Auto` 触发锁相 + 3-tap Q8 重构；③ `rgb565_waveform.cpp` 与 `amp_cpu0_main.cpp` 落地 Q16 线性插值、9-tap `High Res`、`Peak Detect` 与多帧 `Average`；④ WebSocket 波形帧升级为 `sample_format=1` 16-bit LE（`±25000` = 5000 级/格，200× 精度）+ Canvas 圆角抗锯齿；⑤ 将 DDR3 深存储与慢时基动态抽稀记入待做项 `MEM-001` | 三端已验收 |
| 2026-12-02 | Sprint 0/1 | 算法精度与加速专项（经 2 轮独立只读算法审核闭环 0 Blocker / 0 High / 0 Medium）：① 建立 15 组 NumPy/SciPy IEEE 181 + 频谱严格黄金向量库（`163/163 PASS`）；② `ScopeModel` 统一接入 128-bin 直方图 `Vtop/Vbase`（15% 过冲脉冲上升时间误差从 `3500%` 降至 `0.11%`）、精确整周期积分（非整周期 RMS 误差从 `8.74%` 降至 `0.000%`）、`maximumSamples` 包络、全长无降采样混叠分析、AC/GND/反相一致化与 `static_assert(sizeof(ScopeModel) < 64 KiB)`；③ `dsp/src/measurements.cpp` 修复精确落点 PWM 边沿清零 Bug 并改写单遍偏移整数统计（`1.42×` 提速）；④ `dsp/src/spectrum.cpp` 与 `core_fft.cpp` 实现实输入 `N/2` 打包 FFT、周期窗统一、去直流防泄漏（Bin-1 DC 泄漏 `-107.5 dBV`）与 Bin-1 越界拦截（4k double FFT `6.79×` 提速、16k float FFT `4.14×` 提速、`core_fft` 栈空间减半至 8 KiB），ARMv7 `-Werror` 与纯度 0 违规全通过 | Sprint 1 已验收 |
| 2026-12-02 | MEM-001 (Sprint 4) | DDR3 深存储池与无混叠缩放专项（经 4 轮独立只读算法/并发审核清零全部 Blocker/High）：① 在 Zynq-7020 512 MiB DDR3 落地双缓冲 Bank A/B（各 96 MiB，`cpu0_linker.ld` `deep_mem` 正式保留），支持 `Auto / 4 kpts / 64 kpts / 1 Mpts / 10 Mpts` 随时基联动降频（`500 ms/div + 10 Mpts = 2 MSa/s` 全屏 5.0 s 连续无截断）；② 非阻塞分块采集（64 kpts/tick）同步构建 L1/L2/L3 Min/Max 金字塔与全速无混叠统计（零 80 MiB 读回、$O(1)$ 切 Bank），`10 Mpts` 采集期间实机 UI 保持 `65–69 FPS`、`ACQ:MDEPTH` 响应 `~31 ms`；③ 补齐精确量化边界 Normal/Single 触发门控与 C3 毛刺中点对齐、STOP 冻结、全长测量/CSV 导出、v2 向后兼容设置持久化、全循环 `steady_heap_allocs=0` 监控，以及按需 `WS:ZOOM ON` 原始 DDR3 `FSZM` 缩放流（短区间全点扫描不丢 1-sample 毛刺，旧客户端 100% 兼容、零 seq gap、主频不降帧）；实机 `164 FPS` UI / `592 Mbps` TCP / `20,019 B` Web gzip / `0 hw_err / 0 allocs` 全过 | Sprint 4 已验收 |
| 2026-12-02 | ALG-001, ALG-002 (Sprint 2) | 三端同源频谱/FFT 与 10 种数学通道深度升级（经 2 轮独立只读算法/并发审核签发 `PASS`，`0 Blocker / 0 High`）：① `dsp/spectrum` 与 `core_fft` 统一升级至 **7 种周期窗（新增 Kaiser $\beta=8$ 对称查表加速）**、**`1024 / 4096 / 16384` 点动态打包实数 FFT**、矩形窗精确 `sinc` 邻比插值、**`Off / RMS / Max Hold / Min Hold` 线性功率域频谱平均**、**Top-5 峰值表 + `H1..H9` 谐波折叠标注**、实时 **RBW / THD / SNR / SINAD / SFDR / ENOB** 与 512-bin max-hold 显示投影，全 7 窗对标 SciPy `periodogram` 最大误差 **`0.000001 dB`**（门槛 `≤ 0.05 dB`）、亚采样频偏 **`0.000641 bin`**（门槛 `≤ 0.10 bin`）、`core_fft` 与 `dsp` 差异 `0.000000 dB`；② Math 通道扩展至 **10 种运算**（`Add / Sub / Mul / Div / Invert / Abs / Sqrt / d/dt / Integrate / FFT`），修正 `Multiply` 为精确 `V^2/div` 刻度与单位、`Integrate` 零栈静态缓存梯形积分、`Divide` 零除饱和保护与 v3 向后兼容设置持久化；③ 落地 CPU0 统一计算 + `FreescopeAmpSpectrum`（`1144 B` seqlock）+ 按需 `WS:SPEC ON` `FSSP` 二进制频谱流与 `SPEC:POINTS/AVG/WIN/RESET/DATA?` SCPI，Web 端删去浏览器自算 FFT 实现三端读数 100% 同源；Zynq-7020 实机 `64K + 16384 点 Kaiser RMS` 测得 `499,999.94 Hz / -10.97 dBV / THD -79.62 dB / ENOB 9.99`，并发回归 `614.27 Mbps TCP / 164 FPS UI / 20,088 B gzip / 0 hw_err / 0 allocs` 全过 | Sprint 2 已验收 |
| 2026-12-02 | ALG-003, ALG-004, UI-006, UI-010 (Sprint 3) | 高级触发、8-Tap Q14 `sinc(x)` 重构、环形 Roll、持久 Envelope、同步 XY 与持久化 Ref 波形专项（经 3 轮独立只读算法/并发审核签发 `PASS` `0 Blocker / 0 High / 0 Medium / 0 Low` 与 2 轮独立三端 UX 审核签发 `READY FOR RELEASE` `95.2/100`）：① `capture_pipeline.cpp` 切入亚采样 `sinc` 触发锁相（500 组 `fs/6` 抖动由 `0.0304 sample` 降至 `0.0047 sample`，降幅 `6.5×`）；② `dsp/display_dsp` 实现线程安全 64 相位 × 8-tap Q14 Lanczos-4 `sinc(x)` 查表重构（与浮点偏差 `0.0077 LSB`，DC 误差 `0 LSB`，ARMv7 `uint64_t` 长度保护覆盖 10 Mpts），接入 `ScopeModel` / Native / CPU0 `≤ 50 ns/div` 快速时基；③ 三端补齐 **5 类触发**（`Edge / PulseWidth / Runt / Window / SlewRate`）+ 双门限（`Upper / Lower`）真触发资格判决（含 C3 毛刺 Window 准入及后沿对齐、极性/非连续脉冲校验与 10×→1× 探头钳位保护）；④ 三端落地全路径欧几里得环形 `Roll`（`≥ 100 ms/div` 任意平移无零点断层、STOP 精确冻结）、跨全时基且抗 STOP/菜单复位的 Native + Web + Zoom 持久 `Envelope`、CPU0 统一数据源 `refd(256)` 持久化 `Ref` 波形（v4 设置编解码 + `[-12288, 12288]` 校验）及 CPU0 同步时间戳 `xyd(128 pairs)` Web `XY`；⑤ Zynq-7020 实机验证 `Envelope STOP` 100% 保持（`6256 → 6256`）、环形 `Roll` 零平线、并发压测 `536.87 Mbps TCP / 183–188 FPS CPU0 / 53.62 FPS WS (0 seq_gaps) / 20,742 B gzip / 0 hw_err / 0 allocs`，`163/163` 黄金向量与 Purity `0` 违规全过 | Sprint 3 已验收 |
| 2026-12-02 | ALG-002, UI-014 (Sprint 5) | 渲染 `waves/s` 极限加速、8 级位切片 DPO、CPU1/Web 自适应背压与 PL 荧光架构评估专项（独立只读算法/并发审核 `0 Blocker / 0 High`，全部 Medium/Low 同步闭环）：① `amp_cpu0_main.cpp` 落地 16 路 ARMv7 NEON 融合 `y/lo/hi` 跨度提取 + 256 列 L1 常驻微块 + 9 指令/32 像素 **8 级（3-bit）位切片饱和 DPO** 与 7 指令并行衰减，Zynq-7020 实机 `WAVES:BENCH` 刷新纪录（`1ch×256pt 142,500 wfms/s (+13.6%)`、`1ch×1024pt 34,260 wfms/s (+16.1%)`、`4ch×1024pt 4,500 4-ch wfms/s`、`4-Level DPO 2,400 wfms/s`、**新增 `8-Level DPO 1,080 wfms/s`**）；② `publishUi()` 增加 FNV-1a + 字节级去重消除冗余 IPC 拷贝；③ `web_server.c` 落地 `memcpy` 小端打包、逐客户端 `eff_fps` 自适应背压与 `WS:FMT 8/16` 低带宽模式（单帧 `4,192 B` 降半带宽），Web 端补齐 `ws.bufferedAmount` 拖拽背压与自适应带宽切换，实机 `ws_frames_dropped` 由 `95` 骤降至 **`9`（-90.5%）**、`WS 57.20 FPS (0 seq_gaps)`、`553.48 Mbps TCP / 184–190 FPS CPU0 / 0 hw_err / 0 allocs`；④ 产出《[PL侧数字荧光与直方图加速方案.md](../02_硬件与FPGA设计/PL侧数字荧光与直方图加速方案.md)》（纯架构设计，零改动 PL 比特流） | Sprint 5 已验收 |
| 2026-12-02 | Sprint 8 稳定化收官 | 全链路稳定化、多客户端并发、断线重连、`SYST:TEARDOWN` 干净停机与文档全量同步收官：Zynq-7020 实机验证双客户端并发 WebSocket（`59/59 帧、0 seq_gaps`）、5 轮快速断线重连（`ws_clients=0 / mem_err=0 / pbuf_err=0`）、16K Kaiser 频谱（`ENOB 9.99 / THD -79.62 dB`）、`WAVES:BENCH`（`142,380 / 34,260 / 4,560 / 2,400 / 1,080 wfms/s`）、全系统并发压测 + `SYST:TEARDOWN`（`"OK TEARDOWN"`、`536.87 Mbps TCP / 187–189 FPS CPU0 / 57.20 FPS WS / 0 hw_err / 0 steady_heap_allocs`）并自动重启恢复千兆在线；同步更新 `README.md`、`项目总览.md` 与 `三端UI修改表.md` | 全计划验收完成 |
| 2026-12-03 | SIM-001~008, SYNC-001~005 | Round 2 专项（采样率物理模型、模拟器全量 Bug、三端双向同步、多通道 Ref 与三端中英文双语）：① 按 HMCAD1511 物理规格重构采样率（1ch ≤ 1 GSa/s、2ch ≤ 500 MSa/s、3–4ch ≤ 250 MSa/s，30 档规整硬件分频序列，拆分 `adcSampleRateHz` 与显示步长，杜绝 2G/12.5G 与无规律数值）；② `AutoSet` 严格幂等（回退开启通道、修正反相偏置、零均值死区、`ScopeModel::setPreAutoSetHook` 统一全入口自动切满速 250 MSa/s）；③ 解锁 `+ Math` / 导航 `Math` 页、修复状态头局部刷新、Zoom 窗补画 `M1`、补齐 `Bus` 帮助文案与 `setTimebaseSecondsPerDivision` 参考点保持；④ Ref 参考波升级支持 `C1–C4 / M1`（Save/Recall 新增源下拉+动态捕获+开关，FFT/Math 关闭严格拦截并夹紧 `refSource_`，v5 持久化兼容，新增零堆分配 `REF?` IPC seqlock + 整型 IEEE-754 hex 波形快照协议跨端精确同步）；⑤ `HostController` 全量双向同步（`FREESCOPE_CTRL_RESP_MAX` 扩至 1024 B、64 位毫伏防 1000× 溢出、V1 `preProcessedAc`/反相/`screenTime(0..1)` 映射与 `1e-12` 时基容差、TCP `connectionEpoch` 断线重连防旧帧串扰）；⑥ 落地零堆分配 `ui_i18n` 三端双语词典 + Noto Sans SC（SIL OFL 1.1）静态 A8 烘焙中文字库（277 字 × 4 字号，`397,404 B`），`Settings -> Language` 三端实时切换，Web gzip `24,426 B < 24 KiB`；经多轮独立只读复审达成 `0 Blocker / 0 High (PASS)`，全套 12 项门禁校验（含 ARM `-Werror`、`163/163` 黄金向量与 `sizeof(ScopeModel) < 64 KiB`）全部通过 | 已验收（ARM `-Werror` & PC/主机全过） |

---

## 四、Round 2 专项审查：采样率物理模型、模拟器全量 Bug、三端同步、Ref 多通道与中文语言

**审查时间**：2026-12-03
**审查范围**：PC 模拟器（离线 + TCP/USB3 联机）、Zynq 本机屏（CPU0 LVGL + RGB565 直写）、ETH Web 端（`zynq/amp/web/index.html`）

### A. 模拟器端与共享核 Bug 表（SIM）

| 编号 | 级别 | 模块 | 问题根因与源码定位 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 |
| --- | :---: | --- | --- | :---: | :---: | :---: | --- |
| **SIM-001** | P0 | 采样率物理模型 | 1. 离线 `MemoryDepth::Auto` 写死 `250 / secondsPerDivision()` 无上限（20 ns 飙至 `12.5 GSa/s`），固定深度用 `min(12.5e9, pts/(10*tb))` 且 2 的幂点数除 10 格产生 `2.048 GSa/s`、`655.36 MSa/s` 等无规律数值（`scope_model_ui.cpp:132-144`）；<br>2. PC 联机 `wave_protocol.cpp:531` 把显示点数抽点率写入 `effectiveSampleRateHz`，`scope_model_ui.cpp:147` 又 ×4 输出 `"2.00 GS/s / 500 MS/s"`；<br>3. `deep_memory.cpp:123` 用 2 的幂点数直接除 `10*tb` 产生非规整采样率 | 已验收 | 已验收（共享核 + `deep_memory.cpp` + ARM `-Werror`） | 已验收（共享 `hdr.sr`） | 严格按 **HMCAD1511** 规格建模：1 通道开 ≤ `1 GSa/s`、2 通道开 ≤ `500 MSa/s`、3–4 通道开 ≤ `250 MSa/s`；采样率向下吸附至规整硬件分频档（1-2-2.5-5 序列），状态栏统一显示单通道实时采样率（如 `250 MSa/s`），`wave_protocol.cpp` 拆分 `adcSampleRateHz` 与显示坐标步长，彻底杜绝 2G/12.5G 虚假采样率 |
| **SIM-002** | P0 | `AutoSet` 多次点击漂移 | 1. 当前选中通道关闭时仍以该通道算时基并将触发源设到关闭通道；<br>2. 反相通道（`invert=true`）`metrics.meanVolts` 已反号，写 `offsetVolts = -mean/probe` 符号反转；未归零 `triggerDelay` 与 `busPanSeconds_`；<br>3. 微小均值噪声（`> 1e-6 V`）令 `triggerLevel` 非零触发 `amp_capture.cpp:81` 在浅/深存储间切换，导致连续点击 `AutoSet` 跳档变采样率；<br>4. PC 联机未发 `ACQ:AUTO` 而拆发多项命令与回读竞态 | 已验收 | 已验收（`setPreAutoSetHook` 覆盖触屏/按键/SCPI） | 已验收 | `autoset()` 自动回退首个开启通道（全关则开 C1）、修正反相偏置符号、归零 `triggerDelay/busPanSeconds_`、接近零均值（`< 2% Vpp`）自动吸附 `0.0 V`；`ScopeModel::setPreAutoSetHook` 统一在测量前切回满速 `250 MSa/s`；`HostController` 先同步前端再发 `UI:SELECT` + `ACQ:AUTO`；增加连续 10 次 `AutoSet` 严格幂等单测 |
| **SIM-003** | P0 | `+ Math` 与导航 `Math` 死锁 | `scope_model_ui.cpp:636` 在 `!mathEnabled()` 时拦截 `selectPage(MenuPage::Math)`，导航项被禁用，点底部 `+ Math` 只调 `SelectPage` 不启用 Math，三端均无法从 UI 打开 Math 页 | 已验收 | 已验收 | 已验收 | 允许始终打开 `MenuPage::Math` 导航项；点底部 `+ Math` 时若未启用则自动开启 `M1` 并打开 Math 页；同步放宽 `core_storage.cpp` 与 Web `UI:MATH ON` / `UI:PAGE 9` |
| **SIM-004** | P0 | `Ref` 参考波只能存 CH1 | `scope_model.cpp:363` 无源选择器，底部 `+ Ref` 首次点击默认抓 `CH1` 后再点仅开关显示永不换通道；`Save/Recall` 仅有 `Capture Ref`/`Clear Ref`，无法选择 `C1/C2/C3/C4/M1` 与直接开关 | 已验收 | 已验收 | 已验收 | 新增 `refSource_`（支持 `C1/C2/C3/C4/M1`，零破坏 64 KiB 限制），`Save/Recall` 新增 `Ref source` 下拉框、动态标题 `Capture Ref (Cx)`、`Show Ref` 开关；底部 `Ref` 按钮显示已存源（如 `Ref C2` / `Ref M1`）；Math 关闭或 FFT 时严格拒绝 M1 捕获并自动夹紧 `refSource_`（含读档/Preset/删除 Math）；同步 `UI:REF SOURCE/CAPTURE` 与 `REF?` 快照到三端 |
| **SIM-005** | P1 | 状态头采样率不局部刷新 | `scope_view.cpp:184-187` 在 `statusChanged == true` 时只 `invalidate` 时钟格（`x+930..1059`），未刷新 `Acquisition` 格，导致联机/深存储切采样率后顶部不更新 | 已验收 | 已验收 | N/A | `statusChanged` 时刷新整个 `status_` 表面，仅纯 `clockChanged` 时局部刷新时钟格 |
| **SIM-006** | P1 | `Bus` 页 `?` 帮助文案越界 | `amp_scpi.cpp:365-377` 帮助数组 `kHelp[10]` 漏掉索引 `10`（`MenuPage::Bus`），在 Bus 页点 `?` 错显 `Math` 帮助 | N/A | 已验收 | 已验收 | 补齐 `kHelp[11]` 的 `Bus` 帮助并放宽 `std::clamp(..., 0, 10)` |
| **SIM-007** | P1 | Zoom 窗缺 `M1` 与时基定位不一致 | 1. `view_diagrams.cpp:458` Zoom 放大窗只循环 `0..kChannelCount-1` 漏画 `M1`；<br>2. `setTimebaseSecondsPerDivision()` 强行清零 `horizontalPosition`，与 `stepTimebase()` 按参考点保持时间位置行为不一致 | 已验收 | 已验收 | 已一致 | Zoom 窗补齐 `M1` 绘制；`setTimebaseSecondsPerDivision()` 与 `stepTimebase()` 保持同一参考点换算逻辑 |
| **SIM-008** | P2 | 中文语言（三端双语） | 当前三端全英文；`ScopeModel::Settings` 已预留 `Text24 language` 字段并持久化，但未接入 UI 词典与中文字库 | 已验收（截图核验通过） | 已验收（静态 A8 零堆分配 + ARM `-Werror`） | 已验收（`24,426 B` gzip） | 构建零堆分配 `ui_i18n` 双语词典（English / 中文）+ 基于开源 Noto Sans SC（SIL OFL 1.1）烘焙的轻量静态 A8 CJK 回退字库（277 字 × 4 字号，`397,404 B`），`Settings` 页开放真 `Language` 下拉框，三端通过 `UI:LANG` / `ui_json.lang` 同步切换 |

### B. 三端同步问题表（SYNC）

| 编号 | 级别 | 同步链路 | 问题描述 | PC 端 | Zynq 本机端 | Web 端 | 修复方案 |
| --- | :---: | --- | --- | :---: | :---: | :---: | --- |
| **SYNC-001** | P0 | PC `HostController` ↔ Zynq | `HostController` 仅同步基础 12 项，完全不同步 `ACQ:AUTO`、`ACQ:MDEPTH`、`ACQ:TYPE`、`TRIG:TYPE`、`DISP:PERS/STYLE/XY/INT`、`UI:HPOS`、`UI:REF *`、`UI:MATH OP`、`UI:LANG *`，且 `TIM:SCALE` `1e-6` 容差吞掉 `20→50 ns/div` | 已验收 | 已验收（`FREESCOPE_CTRL_RESP_MAX=1024` + 全扩展字段） | 已验收（`ui_json` 自动同步） | 扩展 `HostController` 全量双向同步、`STATE?` 扩展 JSON（含 `rate`/`hpos`/`mdepth`/`atype`/`ttype`/`pers`/`style`/`int`/`xy`/`ref`/`rval`/`rgen`/`rch`/`rsrc`/`math`/`mop`/`lang`）、收窄时基容差至 `1e-12`、新增 `connectionEpoch` 防止 TCP 自动重连旧帧串扰、64 位毫伏防 1000× 溢出 |
| **SYNC-002** | P0 | PC 联机 ↔ Zynq / Web 采样率口径 | PC TCP 用显示点数反算 `effectiveSampleRateHz` 并 ×4，导致 PC 显示 `2.00 GS/s / 500 MS/s` 而板端/Web 显示不同数值 | 已验收 | 已验收 | 已验收 | `DecodedWaveFrame` 区分 `adcSampleRateHz`（状态栏显示）与 `effectiveSampleRateHz`（波形坐标映射），`STATE?` 携带 `rate` 实时同步，三端统一显示 HMCAD1511 单通道实时采样率 |
| **SYNC-003** | P1 | PC ↔ Zynq `CHx:OFFSET` / V1 反相与 AC 往返漂移 | `amp_scpi.cpp` 收到 `CHx:OFFSET` 只改 `offsetDivisions` 未清 `offsetVolts`；`amp_publish` 漏反相符号；PC 端 V1 帧重复应用反相、AC 去均值与 `hpos`；`CHx:OFFSET` 钳位 `±5e6 mV` 截断 1000× | 已验收 | 已验收 | 已验收 | 统一 `CHx:OFFSET` 清零 `offsetVolts`、放宽发送上限至 `±50,000,000 mV`、修正 `amp_publish` 反相偏置符号，PC V1 帧接入 `preProcessedAc` + 去二次反相 + `screenTime(0..1)` 精确映射 |
| **SYNC-004** | P1 | PC ↔ Zynq ↔ Web `Ref` 源与波形同步 | Web/Zynq 缺少 `UI:REF SOURCE <1..5>`、`ui_json` 缺 `rsrc` 字段，PC 联机不同步 Ref 操作，且板端存 M1 后关 Math/切 FFT 时 PC 无法还原 | 已验收 | 已验收 | 已验收 | 扩展 `amp_scpi.cpp`、`ui_json.cpp`、`index.html` 与 `HostController`，区分已存通道 `rch` 与选择器 `rsrc`，并新增 `REF?` 无锁 seqlock + 整型 IEEE-754 hex 波形快照协议，跨端精确同步 C1–C4/M1 参考波形 |
| **SYNC-005** | P2 | PC ↔ Zynq ↔ Web 语言状态同步 | 一端切换中/英文时另外两端未联动 | 已验收 | 已验收 | 已验收 | 新增 `UI:LANG EN|ZH` SCPI 与 `ui_json.lang` / `STATE?.lang` 字段，CPU0 服务端翻译动态菜单与通知，Web 端内嵌紧凑 `data-t` 双语映射，`HostController` 双向同步语言状态 |
