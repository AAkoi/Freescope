#pragma once

#include "acquisition.hpp"

namespace freescope::dsp {

enum class FramebufferFormat : std::uint8_t { Rgb565 = 2, Xrgb8888 = 4 };

struct FabricUsage {
    std::uint64_t bram36 = 0, dsp48 = 0, lut = 0, flipFlop = 0;
};

constexpr FabricUsage kXc7z020Limits{140, 220, 53200, 106400};

struct BudgetConfig {
    AdcMode mode = AdcMode::Single;
    TriggerConfig trigger;
    AcquisitionMode acquisition = AcquisitionMode::Sample;
    std::size_t recordSamples = 16384; // Per channel, records in PS DDR.
    std::size_t ringSamples = 4096;    // Per channel, in PL.
    std::size_t preTriggerSlackSamples = 0; // Additional retention margin, not logic delay.
    std::size_t dmaDecimation = 1;
    std::size_t dmaBytesPerSample = 1;
    double dmaDuty = 1.0;
    double hpEfficiency = 0.90;
    double psReadBytesPerFrame = 0.0;
    double psWriteBytesPerFrame = 0.0;
    double psFramesPerSecond = 30.0;
    double psCyclesPerFrame = 0.0; // Optional measured target workload.
    double ddrEffectiveBytesPerSecond = 1.1e9;
    std::size_t fftSize = 4096;
    bool doubleFft = false;
    bool enablePersistence = true;
    std::size_t width = 2160, height = 1080;
    FramebufferFormat format = FramebufferFormat::Rgb565;
    double refreshHz = 60.0;
    std::size_t framebuffers = 2;
    std::size_t iserdesBeats = 1;
    std::size_t bitslipBeats = 0; // Steady-state register stages. Training excluded.
    FabricUsage occupied{};
};

struct SystemBudget {
    bool valid = false;
    std::size_t channels = 0, lanesPerChannel = 0;
    double sampleRateHz = 0.0;
    std::size_t pipelineBeats = 0, couplingBeats = 0, triggerBeats = 0;
    std::size_t worstCaseRetentionBeats = 0;
    double pipelineNs = 0.0, worstCaseRetentionNs = 0.0;
    std::uint64_t ringBram36 = 0, delayBram36 = 0;
    FabricUsage fabric;
    bool fabricOverflow = false;
    double dmaBurstBytesPerSecond = 0.0, dmaBytesPerSecond = 0.0, hpEffectiveBytesPerSecond = 0.0;
    double psReadBytesPerSecond = 0.0, psWriteBytesPerSecond = 0.0, scanoutBytesPerSecond = 0.0;
    double totalBytesPerSecond = 0.0, burstTotalBytesPerSecond = 0.0;
    bool ddrOverflow = false, ddrBurstOverflow = false, hpBurstOverflow = false, ringSlackOverflow = false;
    std::uint64_t recordBytes = 0, fftBytes = 0, displayBytes = 0, persistenceBytes = 0, ramBytes = 0;
    bool ramOverflow = false;
    double cpuFractionOfOneCore = 0.0;
    bool cpuOverflow = false;
};

constexpr double kPlBeatHz = 125e6;
constexpr double kCpuHz = 666666666.0;
constexpr double kDdrPeakBytesPerSecond = 1.6e9;
constexpr std::uint64_t kDdrBytes = 512ull * 1024 * 1024;

SystemBudget estimateSystemBudget(const BudgetConfig& config);

} // namespace freescope::dsp
