# Freescope DSP

Freestanding C++17 for the host simulator and Zynq-7020 PS. The source library uses caller-owned storage and fixed-capacity arrays. DSP spans borrow their storage. Keep each capture slot and FFT output alive until downstream readers finish.

面向主机仿真器和 Zynq-7020 PS 的独立 C++17 库。信号链、采集、测量、频谱与显示算法使用调用方提供的缓冲区和固定容量数组。下游读完后才可复用采集槽和 FFT 输出缓冲区。

| Interface | Use |
|---|---|
| `src/acquisition.hpp` | Simulated analog/ADC/LVDS chain, synchronized capture, trigger alignment and decimation |
| `src/measurements.hpp` | IEEE 181-style state levels, timing, vertical measurements, math and AutoSetup |
| `src/spectrum.hpp` | Float and double FFT scratch, window gains, one-sided bins and ADC spectral metrics |
| `src/display_dsp.hpp` | Column min/max, shifted sinc interpolation and persistence |
| `src/system_budget.hpp` | XC7Z020 latency, fabric, DDR, DMA, working memory and CPU model |
| `src/dsp_bridge.hpp` | Borrowed record and analysis views for simulator or PS consumers |

## Build and verify / 构建与验证

Run from the repository root in PowerShell. The script locates the requested MinGW and Vitis 2022.2 compilers at the paths in the project brief. Both builds add `-Werror` to the strict C++17 flags. Python runs the source purity check. All executables, ARM objects and compiler temporary files go under `dsp/build/`.

在仓库根目录运行以下命令。构建脚本使用指定的 MinGW 和 Vitis 2022.2 工具链，在严格编译选项上增加 `-Werror`。产物和临时文件位于 `dsp/build/`。

```powershell
powershell -ExecutionPolicy Bypass -File dsp/tools/verify.ps1 All
python dsp/tools/check_dsp_purity.py --strict
```

`Host`, `Bench`, and `Arm` run individual build and verification steps. The verified run passed nine host test groups with zero counted allocations, produced and ran both host executables, and built all ten ARM objects. The purity check scanned all 23 source and header files with zero violations.

## Connect a consumer / 接入下游

In the simulator, keep a `SignalPipeline` with per-channel capture buffers and call `processBeats` as simulated time advances. A new `CapturedRecord::revision` identifies the latest completed capture. On Zynq PS, construct a `CapturedRecord` around the DMA slot with the waveform count, sample rate, decimation, scales, and hardware timing tags. The DMA slot must be synchronized with the CPU before publishing its view.

仿真器按时间推进调用 `processBeats`，以 `revision` 识别完整记录。PS 使用 DMA 槽中的实际数据格式、采样率、抽取倍率和触发标签构造记录。发布前应完成 DMA 所有权与缓存同步。

```cpp
#include "dsp_bridge.hpp"

using namespace freescope::dsp;

void analyzeChannel(const CapturedRecord& record, std::size_t channel,
                    DspChannelSnapshot& snapshot)
{
    snapshot = {};
    snapshot.capture = captureView(record, channel);
    if (snapshot.capture.waveform.samples.empty()) return;
    if (snapshot.capture.maximum.empty()) {
        snapshot.measurements = measure(snapshot.capture.waveform);
    }
}
```

Use the two rails of a `PeakDetect` or `Envelope` record for column rendering. Use a uniformly sampled trace for measurement and FFT. For FFT, pass a power-of-two contiguous slice and `1 / waveform.samplePeriodSeconds` to `computeSpectrum`. `triggerPosition()` returns the fractional trigger coordinate in record points, including the HighRes bucket center. For detailed buffer, timing and calibration conventions, see [DESIGN.md](docs/DESIGN.md).
