#pragma once

#include "scope_model.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::c4 {

/* Double-buffered DDR3 deep memory pool placed in free PS DDR3 on Zynq-7020:
   Bank A: 0x12000000 .. 0x17FFFFFF (96 MiB)
   Bank B: 0x18000000 .. 0x1DFFFFFF (96 MiB)
   Both regions are disjoint from CPU0 (0x00100000..0x02FFFFFF), CPU1 (0x04000000..0x04FFFFFF),
   DMA (0x08000000..0x08FFFFFF), IPC (0x0F000000), FB/BG/RLE (0x10000000..0x117FFFFF),
   and leave 32 MiB spare up to 0x1FFFFFFF. */
constexpr std::uintptr_t kDeepMemoryBankA = 0x12000000u;
constexpr std::uintptr_t kDeepMemoryBankB = 0x18000000u;
constexpr std::uintptr_t kDeepMemoryPhysicalBase = kDeepMemoryBankA;
constexpr std::size_t kDeepMemoryRegionBytes = 0x06000000u; /* 96 MiB per bank */
constexpr std::size_t kDeepChannels = kChannelCount;
constexpr std::size_t kDeepMaxSamples = 10000000u;          /* 10 Mpts per channel */

constexpr std::size_t kDeepL1Block = 16u;
constexpr std::size_t kDeepL2Block = 256u;
constexpr std::size_t kDeepL3Block = 4096u;

constexpr std::size_t kDeepL1Count = (kDeepMaxSamples + kDeepL1Block - 1u) / kDeepL1Block; /* 625,000 */
constexpr std::size_t kDeepL2Count = (kDeepL1Count + 15u) / 16u;                           /* 39,063  */
constexpr std::size_t kDeepL3Count = (kDeepL2Count + 15u) / 16u;                           /* 2,442   */

static_assert(kDeepMemoryBankA + kDeepMemoryRegionBytes == kDeepMemoryBankB,
              "Deep memory banks must be contiguous and disjoint");
static_assert(kDeepMemoryBankB + kDeepMemoryRegionBytes <= 0x20000000u,
              "Deep memory banks exceed 512 MiB Zynq DDR3");

struct DeepMinMax {
    std::int16_t lo;
    std::int16_t hi;
};

struct DeepTriggerConfig {
    TriggerType type = TriggerType::Edge;
    TriggerSlope slope = TriggerSlope::Rising;
    PulseCondition pulseCondition = PulseCondition::Greater;
    double pulseWidthSeconds = 200.0e-9;
    double levelVolts = 0.0;
    double lowerVolts = -0.25;
    double upperVolts = 0.25;
    std::size_t source = 0u;
    CaptureMode captureMode = CaptureMode::Auto;
    bool injectDemoGlitch = true;
    double requestedSampleRateHz = 0.0;
    double maxSampleRateHz = 250.0e6;
};

struct alignas(64) DeepMemoryStorage {
    std::int16_t raw[kDeepChannels][kDeepMaxSamples];
    DeepMinMax l1[kDeepChannels][kDeepL1Count];
    DeepMinMax l2[kDeepChannels][kDeepL2Count];
    DeepMinMax l3[kDeepChannels][kDeepL3Count];
};

static_assert(sizeof(DeepMemoryStorage) <= kDeepMemoryRegionBytes,
              "DeepMemoryStorage exceeds reserved 96 MiB DDR3 deep memory bank");

class DeepMemoryPool {
public:
    /* Bind to one or two caller-provided DDR3 banks. When bankB != nullptr, chunked captures
       stage into the inactive bank while readers continue viewing the active bank atomically. */
    bool attach(DeepMemoryStorage* bankA, DeepMemoryStorage* bankB = nullptr);
    bool attached() const { return banks_[0] != nullptr; }
    bool doubleBuffered() const { return banks_[1] != nullptr; }

    /* Compute timebase-coupled sample rate in [100 Hz, maxSampleRateHz] for a given depth & timebase. */
    static double computeSampleRateHz(std::size_t sampleCount, double secondsPerDivision,
                                      double maxSampleRateHz = 250.0e6);

    /* Begin a non-blocking, chunked capture into the inactive staging bank.
       Active readers continue seeing the previously committed bank until completion.
       In Normal/Single capture modes, returns false without arming a fake trigger if the
       configured trigger (Edge, PulseWidth, Runt, Window, or SlewRate) does not qualify. */
    bool beginChunkedCapture(std::size_t sampleCount, double secondsPerDivision,
                             std::uint64_t revision, const DeepTriggerConfig& trigger,
                             double acquisitionClockSeconds = 0.0);

    bool beginChunkedCapture(std::size_t sampleCount, double secondsPerDivision,
                             std::uint64_t revision, double triggerLevelVolts = 0.0,
                             bool triggerRising = true, std::size_t triggerSource = 0u,
                             double acquisitionClockSeconds = 0.0,
                             CaptureMode captureMode = CaptureMode::Auto);

    /* Advance the in-progress chunked capture by at most maxSamplesPerChannel samples per channel
       (building L1, L2, and L3 Min/Max pyramids plus full-rate aggregates inline — O(1) commit!).
       Returns true on the call that commits the new bank and updates view_. */
    bool stepChunkedCapture(std::size_t maxSamplesPerChannel);

    bool captureInProgress() const { return staging_.active; }
    void cancelStaging() { staging_.active = false; }

    /* Synchronous convenience capture (runs beginChunkedCapture + full chunk). */
    bool captureSimulated(std::size_t sampleCount, double secondsPerDivision,
                          std::uint64_t revision, const DeepTriggerConfig& trigger,
                          double acquisitionClockSeconds = 0.0);

    bool captureSimulated(std::size_t sampleCount, double secondsPerDivision,
                          std::uint64_t revision, double acquisitionClockSeconds = 0.0,
                          double triggerLevelVolts = 0.0, bool triggerRising = true,
                          std::size_t triggerSource = 0u,
                          CaptureMode captureMode = CaptureMode::Auto);

    /* Load externally provided channel samples into the inactive (or single) bank, build all
       3 pyramid levels + exact full-rate aggregates, and commit atomically. */
    bool loadRawAndBuild(std::size_t sampleCount, double sampleRateHz, double voltsPerCode,
                         std::uint64_t revision);

    /* Exact inclusive [min, max] query across [first, last] on the active committed bank.
       Complexity: O(ceil((last - first + 1) / 4096) + 1) — mathematically identical to brute force. */
    DeepMinMax queryMinMax(std::size_t ch, std::size_t first, std::size_t last) const;

    /* Raw sample pointers (active bank for read, staging bank for external raw load). */
    const std::int16_t* channelData(std::size_t ch) const;
    std::int16_t* mutableChannelData(std::size_t ch);
    std::size_t activeSampleCount() const { return activeCount_; }
    double sampleRateHz() const { return sampleRateHz_; }
    double voltsPerCode() const { return voltsPerCode_; }
    std::uint64_t revision() const { return revision_; }
    const ExternalCaptureView& captureView() const { return view_; }

    /* Verify whether ptr points to the currently active bank's raw buffer for channel ch. */
    bool ownsChannelPointer(std::size_t ch, const std::int16_t* ptr) const;

private:
    struct ChannelAgg {
        std::int16_t lo = 32767;
        std::int16_t hi = -32768;
        std::int64_t sumQ8 = 0;
        double sumSqQ8 = 0.0;
        double freqHz = 0.0;
    };

    struct StagingState {
        bool active = false;
        std::size_t bankIndex = 0;
        std::size_t targetCount = 0;
        std::size_t cursor = 0;
        double sampleRateHz = 250.0e6;
        double voltsPerCode = 2.0 / 256.0;
        std::uint64_t revision = 0;
        std::uint64_t phase[kDeepChannels]{};
        std::uint64_t phaseStep[kDeepChannels]{};
        double freqHz[kDeepChannels]{};
        ChannelAgg agg[kDeepChannels]{};
        std::int16_t l2Lo[kDeepChannels]{};
        std::int16_t l2Hi[kDeepChannels]{};
        std::int16_t l3Lo[kDeepChannels]{};
        std::int16_t l3Hi[kDeepChannels]{};
        std::size_t glitchPos = 0;
        bool injectGlitch = false;
    };

    DeepMemoryStorage* activeStorage() const { return banks_[activeBank_]; }
    std::size_t stagingBankIndex() const { return banks_[1] != nullptr ? (1u - activeBank_) : 0u; }
    void buildL2L3ForChannel(DeepMemoryStorage* storage, std::size_t ch, std::size_t count);
    void buildFullPyramidAndAgg(DeepMemoryStorage* storage, std::size_t ch, std::size_t count,
                                double fs, double voltsPerCode, ChannelAgg& agg);
    void commitBank(std::size_t bankIndex, std::size_t count, double fs, double voltsPerCode,
                    std::uint64_t revision, const ChannelAgg agg[kDeepChannels]);

    DeepMemoryStorage* banks_[2]{nullptr, nullptr};
    std::size_t activeBank_ = 0;
    std::size_t activeCount_ = 0;
    double sampleRateHz_ = 250.0e6;
    double voltsPerCode_ = 2.0 / 256.0;
    std::uint64_t revision_ = 0;
    ExternalCaptureView view_{};
    StagingState staging_{};
};

/* Global Zynq DDR3 pool singleton (attached to Bank A & Bank B on target). */
DeepMemoryPool& deepMemoryPool();

} // namespace freescope::c4
