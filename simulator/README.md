# Freescope 桌面模拟器

**状态：界面按 MXO5 用户手册第四章重做，功能仍为模拟数据**

C++17 / LVGL 9 / SDL2 的电脑端原型。逻辑画布为横向 2160 × 1080（2:1）。界面样式参考 `MXO5_UserManual_en_15.pdf` 第四章图 4-1、4-5、4-6、4-7、4-8，不再带自制标题栏、状态栏和圆角卡片。视觉规范见 [DESIGN.md](DESIGN.md)，截图见 [docs/screens](docs/screens)。

## 屏幕分区

| 区域 | 位置 | 内容 |
|---|---|---|
| 工具栏 | y 0–84，左侧 | Undo、Redo、Measure、Zoom、Annotate、Add Spectrum、Delete、Add Cursor、Run/Stop、Preset、齿轮 |
| 状态头 | y 0–84，右侧 | Trigger、Horizontal、Acquisition、Info、日期时间、Freescope 标志 |
| 图表区 | y 84–984 | 通栏黑底 SmartGrid，顶部 Diagram Set 页签和 `+` |
| 结果表 | 图表区底部 | 添加测量或光标后出现，图表自动让出高度 |
| 信号栏 | y 984–1080 | 已启用通道卡（C1 100 mV/ 等）、未启用通道和 Math/Ref/Spec 激活键、`Menu` |
| 菜单叠层 | 覆盖图表区右侧 | 右侧导航栏（Vertical … Save/Recall）和设置对话框（通道页签、左侧分区栏、双列参数块） |

## 操作

- 点击信号栏的通道卡：选中通道并打开 Vertical 对话框。拖动通道卡到图表上：松开位置在中部是叠加，在边缘是左/右/上/下新建图表，松开前显示蓝色预览区。
- 点击图表：选中该图表的通道。水平拖动平移时基位置，垂直拖动移动当前通道位置（Trigger 页时拖动触发电平）。拖动图间分隔线调整比例。
- 光标开启后可直接拖动 X1/X2。Zoom 开启后点击或拖动图表设置缩放窗口。
- 对话框中，开关块点击切换，下拉块点击切换到下一项，数值块使用 `−`/`+`。鼠标滚轮模拟旋钮，对当前参数块调整，菜单关闭时调整选中通道的垂直档位。
- 触发状态为 Auto、Normal、Single、Force、Stop 的组合，状态头显示 `Auto` / `Ready` / `Trig'd` / `Stop`。触发后波形稳定，未触发时 Auto 会自由滚动。

波形、采样率、记录长度和读数均为软件模拟值，不代表 Freescope 硬件规格。

## 构建和运行

需要 CMake 3.20 或更高版本、Ninja、MSYS2 MinGW 工具链。首次配置会下载固定版本的 LVGL 和 SDL2 源码。在 PowerShell 中：

    .\build.ps1
    .\build.ps1 -Run

CMake 配置时将 `assets/fonts` 中的 Barlow Semi Condensed（OFL 授权）嵌入程序。运行时无需字体文件。缺少字形或字体初始化失败时使用 LVGL 自带字体。

命令行选项：

    freescope_simulator.exe --native             # 按显示器工作区自动选择设备像素尺寸，窗口默认行为
    freescope_simulator.exe --pixel-native       # 1:1 像素显示
    freescope_simulator.exe --scale 0.5          # 指定 0.4–1.0 的绘制比例，--zoom 是兼容别名
    freescope_simulator.exe --page 2             # 启动时打开菜单第 N 页，0 Vertical … 7 Save/Recall
    freescope_simulator.exe --layout 2           # 选中第二个 Diagram Set
    freescope_simulator.exe --do toolbar:2       # 启动时执行模型动作，可重复
    freescope_simulator.exe --click 230,40       # 截图前按设备像素注入点击，可重复
    freescope_simulator.exe --capture out.bmp    # 保存画布后退出，默认 2160 × 1080
    freescope_simulator.exe --bench 300          # 软件渲染下每个场景计时 300 帧后退出

`--do` 支持 `toolbar:N`、`page:N`、`section:N`、`channel:N`、`toggle:N`、`tile:N:±1`、`closemenu`、`single`、`advance:毫秒`、`drop:通道:区域`。无桌面环境下截图：

    $env:SDL_VIDEODRIVER = "offscreen"
    .\build-pc2\freescope_simulator.exe --capture ui.bmp --page 0
    .\build-pc2\freescope_simulator.exe --capture ui-half.bmp --scale 0.5 --click 1050,515
    .\build-pc2\freescope_simulator.exe --bench 300

基准测试包含全屏刷新、Vertical 菜单打开和停止采集三个场景，输出帧耗时、失效次数、绘制任务数及内存用量。测试方法和实测结果见 [docs/PERF.md](docs/PERF.md)。

## 模型测试

用 MinGW g++ 运行模型测试，用 CMake 运行渲染测试。

    New-Item -ItemType Directory -Force build-tests
    $model = @(Get-ChildItem src -Filter 'scope_model*.cpp' | ForEach-Object FullName)
    $core = $model + @('src/scope_dialog.cpp', 'src/scope_format.cpp', 'src/waveform_raster.cpp') + @(Get-ChildItem src -Filter 'core_*.cpp' | ForEach-Object FullName)
    $protocol = @(Get-ChildItem ../dsp/src -Filter 'protocol_*.cpp' | ForEach-Object FullName)
    g++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc -I../dsp/src $core $protocol tests/model_tests.cpp -o build-tests/model_tests.exe
    .\build-tests\model_tests.exe
    cmake --build build-pc2 --target render_tests
    .\build-pc2\render_tests.exe
    python -I tools/check_core_purity.py --strict

覆盖触发状态机、撤销重做、1-2-5 档位、对话框内容、拖放排布、预设复位和时间轴一致性。

## 目录结构

    simulator/
    ├── DESIGN.md            视觉规范（stitch-skills design-md 格式）
    ├── docs/                逻辑接口约定、实现说明、截图
    ├── assets/fonts/        Barlow Semi Condensed
    ├── src/
    │   ├── scope_model.*    仪器状态与行为，不依赖 LVGL
    │   ├── scope_dialog.cpp 菜单对话框内容
    │   ├── scope_format.*   数值格式化
    │   ├── scope_ui_state.hpp  模型提供给界面的状态结构
    │   ├── scope_view.*     界面入口、输入分发
    │   ├── view_*.cpp       工具栏、状态头、图表、信号栏、导航栏、对话框
    │   ├── ui_*.cpp/hpp     主题色、字体、绘图和图标
    │   ├── waveform_*       波形光栅器，不依赖 LVGL
    │   └── platform_*       显示、输入、时钟和存储接口
    └── tests/               模型和光栅器测试

界面读取 `scope_ui_state.hpp` 中的结构，并通过 `ScopeModel::dispatch` 报告操作。分层、坐标换算和内存约定见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## Zynq-7020 移植

裸机配置、帧缓冲与输入模板、DDR 用量和首帧调试步骤见 [docs/ZYNQ_PORTING.md](docs/ZYNQ_PORTING.md)。
