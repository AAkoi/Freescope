#include "dsp_bridge.hpp"
#include "display_dsp.hpp"
#include "system_budget.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace freescope::dsp;

constexpr std::size_t kSize = 16384;
constexpr std::size_t kPixels = 2160;
std::uint8_t raw[kSize];
std::int8_t codes[kSize], ring[kSize + 128];
std::int16_t samples[kSize], record[kSize];
float real[kSize], imag[kSize], bins[kSize / 2 + 1], pixels[kPixels];
double realDouble[kSize], imagDouble[kSize];
DisplayColumn display[kPixels];
volatile double resultSink = 0.0;

template<class Operation>
void bench(const char* name, std::size_t samplesPerFrame, int frames, Operation operation)
{
    resultSink = operation(0);
    const auto start = std::chrono::steady_clock::now();
    for(int i = 0; i < frames; ++i) resultSink = operation(i);
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / frames;
    std::printf("%-27s %10.2f us/frame %10.2f Munits/s\n", name, us, static_cast<double>(samplesPerFrame) / us);
}

double mb(double bytes) { return bytes / 1e6; }

void printBudget()
{
    const char* modeNames[]{"1 x 1000", "2 x  500", "4 x  250"};
    const AdcMode modes[]{AdcMode::Single, AdcMode::Dual, AdcMode::Quad};
    std::puts("\nZynq-7020 model (MB/s decimal, 1100 MB/s effective DDR, 900 MB/s effective HP)");
    std::puts("ch x MSPS    Display     Hz Duty   ADC  PSrd  PSwr  Scan AvgDDR Burst  DDR(avg/burst) HP  Beats/Ret  ns    BRAM DSP   LUT    FF   MiB");
    for(std::size_t i = 0; i < 3; ++i) {
        BudgetConfig c;
        c.mode = modes[i];
        c.psReadBytesPerFrame = 65536;
        c.psWriteBytesPerFrame = 32768;
        for(const auto format : {FramebufferFormat::Rgb565, FramebufferFormat::Xrgb8888}) {
            c.format = format;
            for(const double refresh : {30.0, 60.0}) {
                c.refreshHz = refresh;
                for(const double duty : {1.0, 0.1}) {
                    c.dmaDuty = duty;
                    const auto b = estimateSystemBudget(c);
                    std::printf("%s     %-8s  %.0f %.1f %6.0f %5.1f %5.1f %5.1f %6.1f %6.1f"
                                "      %s/%s        %s     %zu/%zu   %4.0f  %4llu %3llu %5llu %5llu %5.1f\n",
                                modeNames[i], format == FramebufferFormat::Rgb565 ? "RGB565" : "XRGB8888",
                                refresh, duty, mb(b.dmaBytesPerSecond), mb(b.psReadBytesPerSecond),
                                mb(b.psWriteBytesPerSecond), mb(b.scanoutBytesPerSecond), mb(b.totalBytesPerSecond),
                                mb(b.burstTotalBytesPerSecond), b.ddrOverflow ? "Y" : "N",
                                b.ddrBurstOverflow ? "Y" : "N", b.hpBurstOverflow ? "Y" : "N",
                                b.pipelineBeats, b.worstCaseRetentionBeats, b.pipelineNs,
                                static_cast<unsigned long long>(b.fabric.bram36),
                                static_cast<unsigned long long>(b.fabric.dsp48),
                                static_cast<unsigned long long>(b.fabric.lut),
                                static_cast<unsigned long long>(b.fabric.flipFlop),
                                static_cast<double>(b.ramBytes) / (1024.0 * 1024.0));
                }
            }
        }
    }
}
} // namespace

int main()
{
    for(std::size_t i = 0; i < kSize; ++i) {
        const double phase = kTwoPi * static_cast<double>(i) / 96.0;
        raw[i] = static_cast<std::uint8_t>(128 + std::lround(72.0 * std::sin(phase)));
        samples[i] = static_cast<std::int16_t>(std::lround(72.0 * 256.0 * std::sin(phase)));
    }
    CalibrationTable table;
    table.core[0] = {16, 16700};
    table.core[1] = {-16, 16000};
    PlCalibration calibration;
    calibration.configure(AdcMode::Single, false, table);
    bench("PL calibration", kSize, 550, [&](int i) {
        calibration.process(0, 0, raw, kSize, codes);
        return codes[static_cast<std::size_t>(i)];
    });

    TriggerConfig triggerConfig;
    TriggerEngine trigger;
    trigger.configure(triggerConfig, 8);
    bench("PL edge trigger", kSize, 350, [&](int) {
        trigger.reset();
        for(std::size_t i = 0; i < kSize; i += 64) {
            trigger.process(static_cast<SampleIndex>(i), codes + i, 64);
            TriggerEvent event;
            while(trigger.pop(event)) {}
        }
        return static_cast<double>(trigger.detected());
    });

    AcquisitionConfig capture;
    capture.acquisition = AcquisitionMode::HighRes;
    capture.capture = CaptureMode::Force;
    capture.points = kSize / 4;
    capture.preTriggerSamples = 0;
    capture.decimation = 4;
    AcquisitionBuffers buffers;
    buffers.ring[0] = {ring, sizeof(ring)};
    buffers.primary[0] = {record, kSize};
    AcquisitionEngine engine;
    if(!engine.configure(capture, buffers, triggerConfig, 0, 1, 8, 1e9)) return EXIT_FAILURE;
    bench("Acquisition HighRes x4", kSize, 180, [&](int i) {
        engine.force();
        if(engine.process({{{codes, kSize}, {}, {}, {}}}) != 1) std::abort();
        return engine.record().primary[0][static_cast<std::size_t>(i)];
    });

    const WaveformView waveform{{samples, kSize}, {}, 1e-9};
    bench("Measurement suite", kSize, 180, [&](int) {
        const auto m = measure(waveform);
        return m.frequency.value + m.riseTime.value + m.cycleRms.value;
    });

    for(const std::size_t n : {1024u, 4096u, 16384u}) {
        char label[32];
        std::snprintf(label, sizeof(label), "FFT %zu float + Hann", n);
        bench(label, n, 160, [&](int) {
            const auto fftView = computeSpectrum({samples, n}, {}, 1e9, SpectrumWindow::Hann,
                                                 {real, n}, {imag, n}, {bins, n / 2 + 1});
            return findSpectrumPeak(fftView).vrms;
        });
        std::snprintf(label, sizeof(label), "FFT %zu double + Hann", n);
        bench(label, n, 160, [&](int) {
            const auto fftView = computeSpectrum({samples, n}, {}, 1e9, SpectrumWindow::Hann,
                                                 {realDouble, n}, {imagDouble, n}, {bins, n / 2 + 1});
            return findSpectrumPeak(fftView).vrms;
        });
    }

    bench("Lanczos sinc 16 taps", kPixels, 120, [&](int i) {
        if(!reconstructSinc({samples, 512}, {0, 512, -0.26}, {pixels, kPixels}, 16)) std::abort();
        return pixels[static_cast<std::size_t>(i)];
    });
    bench("Min/max decimation", kSize, 450, [&](int i) {
        if(!decimateMinMax({samples, kSize}, {}, {-0.5, static_cast<double>(kSize) - 0.5, -0.26},
                           {display, kPixels})) std::abort();
        return display[static_cast<std::size_t>(i)].max;
    });
    printBudget();
}
