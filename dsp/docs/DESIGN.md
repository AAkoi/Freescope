# Freescope DSP design / 设计说明

## Signal chain / 信号链

`AnalogSource → FrontEnd → Hmcad1511Model → optional LVDS → PlCalibration → TriggerEngine and AcquisitionEngine`

The source evaluates a deterministic continuous-time waveform at the front end's oversampled clock. The front end applies AC coupling, gain and offset, bilinear low-pass sections, and an ADC input clamp. When a low-pass is active, noise normalization uses a 512-point integration of its digital power response, including the AC high-pass when selected. ADC conversion linearly interpolates the oversampled grid at the skewed and jittered sampling instant, applies per-core errors and INL, then quantizes against monotonic decision boundaries. Adjacent simulation beats share the two grid boundary points. The optional LVDS path shifts and inverts bits per lane, then reconstructs the previous beat's bytes. The trainer resolves slip and polarity with sync and ramp data.

模拟前端先在过采样网格上完成耦合、增益、带宽限制与限幅。ADC 在含通道时序误差和随机孔径抖动的时刻线性插值，再施加各核心的偏置、增益及非线性并量化。相邻 beat 共用网格边界样点。LVDS 训练利用同步码和斜坡码确定移位和极性。当前模型中的 lane 顺序、测试码与增益表沿用项目的行为模型假设，板级实现需要按真实 ADC 配置核对。

## Numeric formats and partition / 数值格式与分工

| Data | Representation |
|---|---|
| Serialized ADC sample | 8-bit offset binary or two's complement |
| Corrected PL sample | Signed 8-bit code, −128 through +127 |
| Offset and gain coefficients | Signed Q4 offset, unsigned Q14 multiplier |
| Captured record | Signed Q8.8, one ADC code equals 256 counts |
| Frame average accumulator | Signed int32 per record point, up to 256 Q8.8 frames |
| Display persistence | uint16 saturating entries, Q0.16 decay multiplier with 65536 as unity |

The PL calibration arithmetic computes `t = code × 16 − offsetQ4` and `p = t × gainQ14`. It rounds `p / 2^18` half up and saturates to int8. The golden model uses a wide product for the full coefficient range. The PL design assigns one multiply to each of eight lanes and budgets three pipeline beats. PS estimates offset and gain from per-core means and AC RMS, and fits a sine for ADC residual ENOB and sampling skew. Fits assume a suitable tone near the starting frequency. Skew estimation is diagnostic and the current PL correction contains only offset and gain.

全采样率路径由 PL 负责，包含解串、校准、触发和环形缓存。PS 负责校准参数估计、亚采样触发对齐、测量、FFT 和显示。校准乘法先以 Q18 计算，再舍入到有符号 8 位。Q8.8 记录保留抽取平均得到的分数码。

## Capture and timing / 采集与时序

Single, Dual and Quad deliver 8, 4 and 2 samples per channel per beat. The nominal beat is 8 ns. A comparator event found at raw sample `d` becomes visible at the sample-clock tick `(floor(d/L) + 1 + T + C + I) × L`, where `L` is samples per channel per beat, `T` is three beats for Edge and four for qualified trigger kinds, `C` is zero for DC, two for HF reject, or one for LF reject, and `I` is the modeled input pipeline. `I` is three calibration beats plus one beat when the optional LVDS receiver is enabled. `TriggerEngine` can model additional stages directly. In the integrated acquisition path it operates on the calibrated clock, and the controller converts event visibility back to the input-clock epoch.

For HF reject the eight-tap boxcar delays the trigger by 3.5 samples. The engine subtracts three samples from the tagged index. The PS uses the expected −0.5-sample residual to select the nearest unfiltered edge crossing and falls back to that residual if the crossing is ambiguous or absent. Linear, bracketed cubic and eight-tap Lanczos sinc are available. LF reject uses a tracked beat DC estimate, so the capture uses the coarse index for LF reject. Qualified triggers report the qualifying sample, and synthetic triggers report the timeout or requested arm point.

The raw window begins at `trigger.index + horizontalOffsetSamples − preTriggerSamples` and spans `points × decimation` samples. Raw ring capacity includes visibility latency and the local crossing neighborhood. The controller checks every trigger event as it becomes visible, even when the caller splits a beat across chunks. Digital events are accepted only when armed and outside holdoff, with holdoff counted from the preceding accepted trigger tag. A pending capture owns the controller until its post-trigger data is complete. Auto waits out the trigger visibility horizon so a real crossing at the timeout boundary takes priority. Single and Force finish one published record. Stop retains the rolling input history for subsequent arming.

环形缓存以原始 ADC 样点号寻址，触发事件带有独立的可见时刻。捕获长度按原始样点计算，和调用方分块方式无关。释抑从已接收的触发样点开始计数。HF reject 先消除三点整数延时，再在未经触发滤波的记录上细化剩余相位。未匹配到对应边沿时采用半个样点补偿。

Sample uses the first sample in each bucket. PeakDetect records both extrema, preserving a narrow event at slow timebases. HighRes averages a boxcar centered at `(M − 1) / 2` raw samples within the bucket. Independent wideband noise falls by √M and ideal resolution improves by ½ log₂ M bits. Average accumulates independent, trigger-index-aligned records in groups of N. Its trigger metadata describes the final constituent frame, and fractional phase is not resampled before accumulation. Envelope tracks the running extrema across captures until `clearAggregation()` or reconfiguration.

## Analysis and display / 分析与显示

Pulse state levels use the weighted means of the two dense histogram neighborhoods. A concentration test avoids treating the endpoints of ordinary sine or triangle records as pulse states. Rise/fall use configurable fractional thresholds and interpolated crossings. The middle threshold uses a Schmitt band to qualify width, duty and period edges. Area and cycle statistics use piecewise-linear integration, including fractional intervals at the cycle endpoints. Delay reports B minus A, wrapped to A's nearest cycle when a period is available. With that convention, a lagging B has negative phase. Clipping flags report rail observations. Each measurement's validity indicates whether the algorithm produced a result. Statistics use Welford population variance.

FFT bins use periodic cosine windows with coherent gain `mean(w)` and ENBW `N Σw² / (Σw)²`. The FFT windows the centered record and reports the unwindowed mean magnitude in bin zero. For interior bins, one-sided RMS magnitude is `√2 |X[k]| / (N × coherentGain)`. Nyquist uses the undoubled magnitude. Spectral metrics integrate bin powers divided by ENBW, mask DC and the fundamental lobe, and classify harmonics folded at Nyquist by their window lobe widths. SFDR compares the fundamental with the strongest remaining spur lobe. This approach assumes a dominant isolated tone and sufficiently separated harmonic lobes. Close or overlapping spectral components and sidelobes limit the estimates. The peak finder interpolates logarithmic magnitude quadratically and corrects the shoulder ratio with the finite window response. Periodic Hann and FlatTop support accurate off-bin amplitude with this correction.

Float and double use identical butterfly structure and double-precision twiddle recurrence. At 16,384 points, two float scratch buffers occupy 128 KiB, and double scratch occupies 256 KiB. Both use 32,772 bytes for the separate one-sided float output if the caller keeps it. The tests compare both precision paths on the same off-bin tones. The host timing table records the tested implementations. Cortex-A9 runtime remains unmeasured.

密集记录按经过触发偏移的横坐标映射到像素列并保留每列极值。稀疏记录在像素中心进行 Blackman 或 Lanczos 加窗的 sinc 插值，端点向记录外延伸。Persistence 用定点乘法衰减饱和命中计数。频谱窗的相干增益用于幅值校正，ENBW 用于噪声功率积分，分辨率受记录长度及窗主瓣宽度限制。

## Zynq-7020 budget / 资源与带宽

The device baseline is XC7Z020 with 140 BRAM36, 220 DSP48E1, 53,200 LUT and 106,400 FF. The 666.67 MHz Cortex-A9 shares one 16-bit DDR3 interface at 400 MHz. Its theoretical DDR limit is 1.6 GB/s and physical capacity is 512 MiB. `BudgetConfig::occupied` can include resources from the existing placed design. `psCyclesPerFrame` accepts measured target cycles and reports the fraction of one A9 core. At 30 frames/s, one core has about 22.2 million cycles per frame. These cycle and bandwidth estimates use the clock and topology from the [hardware baseline](../../zynq/HARDWARE.md).

The default modeled Edge/DC path is 7 beats or 56 ns across ISERDES, calibrated sample handling and trigger logic. The worst-case visibility/retention allowance is 8 beats or 64 ns with no added pre-trigger slack. With Width and HF reject, registered latency is 10 beats or 80 ns. Explicit pre-trigger slack adds retention rather than comparator latency. A 4,096-sample-per-channel ring uses 1, 2 or 4 BRAM36 tiles in the three modes, using 512×72 tiles for the aggregate 64-bit beat. The default fabric estimate is 8 DSP48E1, 1,114 LUT and 1,564 FF, excluding existing occupied resources. Long delay lines allocate additional BRAM. These are model results, with LUT/FF estimates to be checked against synthesized RTL.

The benchmark's bandwidth scenarios use a 64-bit HP port at 125 MHz, 90% HP efficiency, 1.10 GB/s effective DDR, a one-byte ADC sample, and 3.0 MB/s of modeled PS traffic. The three modes have the same 1,000 MB/s aggregate raw ADC rate. The table uses decimal MB/s and summarizes the output of the budget model.

| 2160×1080 scanout | Scanout | Continuous DDR | 10% triggered average DDR | During active burst |
|---|---:|---:|---:|---:|
| RGB565, 30 Hz | 140.0 | 1,142.9 | 242.9 | 1,142.9 |
| RGB565, 60 Hz | 279.9 | 1,282.9 | 382.9 | 1,282.9 |
| XRGB8888, 30 Hz | 279.9 | 1,282.9 | 382.9 | 1,282.9 |
| XRGB8888, 60 Hz | 559.9 | 1,562.8 | 662.8 | 1,562.8 |

The 10% duty case passes the average DDR check while active bursts exceed the assumed 900 MB/s single-port capacity. ADC DMA can drain buffered records at a lower paced rate, or PL can reduce payload before DDR using decimation. A 16,384-point record per channel, shared 4,096-point float FFT workspace, double framebuffer and per-channel full-screen persistence use 13.4 MiB for Single/RGB565 and 35.8 MiB for Quad/XRGB8888 in the printed scenarios.

DDR 的理论峰值由时钟和位宽计算，表中有效吞吐、DMA 占空比与 HP 效率是模型输入。触发降低平均流量，但数据搬运期间仍须考虑端口和 DDR 的瞬时带宽。资源表用于设计预算，实板吞吐和 CPU 时间须在后续目标程序中测量。

## Verification / 验证结果

MinGW GCC 14.1.0 built and ran both programs under the strict flags with zero warnings. Nine asserted test groups passed. Global C++ allocation counters observed zero allocations while the DSP tests ran. Purity scanned 23 source files and found zero violations. The Vitis 2022.2 Cortex-A9 hard-float build compiled all ten units with zero warnings.

| Deterministic host test | Measured |
|---|---:|
| Bessel4 step overshoot | 0.8776% |
| Butterworth4 cutoff | −3.0103 dB |
| Front-end noise, 0.020 V target | 0.019909 Vrms |
| Ideal / noisy ADC ENOB | 8.027 / 5.226 bits |
| Interleaving spur suppression | 42.95 dB |
| Trigger RMS, coarse / linear / cubic | 0.567346 / 0.005432 / 0.005783 samples |
| Noise reduction, HighRes M=16 / Average N=16 | 4.007× / 4.043× |
| Pulse rise time, 32 µs reference with overshoot | 31.9937 µs |
| Off-bin amplitude error, Hann / FlatTop | −0.000013 / −0.000004 dB |
| FFT SNR / THD / SFDR | 49.32 / −39.97 / 39.97 dB |
| FFT SINAD-derived ENOB | 6.268 bits |
| 16-tap sinc RMS, Lanczos / Blackman | 0.01960 / 0.00884 ADC codes |

The PC benchmark uses `steady_clock`, `-O2` and warmed caller-owned buffers. Calibration, trigger, HighRes, measurements and min/max process 16,384 samples/frame. Sinc reconstructs 2,160 columns/frame. FFT rows include windowing and peak estimation. Host timings are elapsed averages from the verification run.

| Host benchmark | µs/frame | MSPS or Mcolumns/s |
|---|---:|---:|
| PL calibration | 53.32 | 307.26 |
| PL edge trigger | 62.40 | 262.57 |
| Acquisition HighRes x4 | 173.27 | 94.56 |
| Measurement suite | 288.31 | 56.83 |
| FFT 1024 float + Hann | 57.48 | 17.81 |
| FFT 1024 double + Hann | 57.31 | 17.87 |
| FFT 4096 float + Hann | 202.55 | 20.22 |
| FFT 4096 double + Hann | 310.43 | 13.19 |
| FFT 16384 float + Hann | 1560.38 | 10.50 |
| FFT 16384 double + Hann | 1938.67 | 8.45 |
| Lanczos sinc 16 taps | 2587.88 | 0.83 |
| Min/max decimation | 37.53 | 436.57 |

| Cortex-A9 object | Text bytes |
|---|---:|
| `acquisition.o` | 7940 |
| `analog_source.o` | 2656 |
| `display_dsp.o` | 1584 |
| `front_end.o` | 2736 |
| `hmcad1511.o` | 4152 |
| `measurements.o` | 7652 |
| `pl_calibration.o` | 4032 |
| `spectrum.o` | 6224 |
| `system_budget.o` | 1900 |
| `trigger_engine.o` | 4996 |
| Total | 43,872 |

`arm-none-eabi-size -t` reported zero data and BSS bytes for the DSP objects. The total covers object sections before firmware linking and excludes caller buffers and linked runtime code. The build verifies the ARM ABI and compiler diagnostics. The ADC-to-display results above come from the host model and the Zynq tables are calculated budgets.
