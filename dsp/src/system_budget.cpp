#include "system_budget.hpp"

#include "display_dsp.hpp"

#include <cmath>

namespace freescope::dsp {
namespace {

constexpr std::uint64_t ceilDiv(std::uint64_t a, std::uint64_t b)
{
    return a / b + (a % b != 0 ? 1u : 0u);
}

bool exceeds(std::uint64_t used, std::uint64_t occupied, std::uint64_t limit)
{
    return occupied > limit || used > limit - occupied;
}

bool nonnegative(double x) { return std::isfinite(x) && x >= 0.0; }

} // namespace

SystemBudget estimateSystemBudget(const BudgetConfig& c)
{
    SystemBudget b;
    if((c.mode != AdcMode::Single && c.mode != AdcMode::Dual && c.mode != AdcMode::Quad) ||
       c.dmaDecimation == 0 || c.dmaBytesPerSample == 0 || c.dmaBytesPerSample > 8 ||
       !nonnegative(c.dmaDuty) || c.dmaDuty > 1.0 || !(c.hpEfficiency > 0.0 && c.hpEfficiency <= 1.0) ||
       !nonnegative(c.psReadBytesPerFrame) || !nonnegative(c.psWriteBytesPerFrame) ||
       !nonnegative(c.psFramesPerSecond) || !nonnegative(c.psCyclesPerFrame) || !nonnegative(c.refreshHz) ||
       !(c.ddrEffectiveBytesPerSecond > 0.0 && c.ddrEffectiveBytesPerSecond <= kDdrPeakBytesPerSecond) ||
       c.recordSamples > UINT32_MAX || c.ringSamples > UINT32_MAX || c.preTriggerSlackSamples > INT32_MAX ||
       c.iserdesBeats > 1024 || c.bitslipBeats > 1024 || c.width > 65535 || c.height > 65535 ||
       c.framebuffers > 256 ||
       (c.fftSize != 0 && (c.fftSize < 64 || c.fftSize > 16384 || (c.fftSize & (c.fftSize - 1)) != 0)) ||
       (c.format != FramebufferFormat::Rgb565 && c.format != FramebufferFormat::Xrgb8888)) return b;
    b.valid = true;
    b.channels = channelCount(c.mode);
    b.lanesPerChannel = samplesPerFrame(c.mode);
    b.sampleRateHz = kPlBeatHz * static_cast<double>(b.lanesPerChannel);
    b.couplingBeats = c.trigger.coupling == TriggerCoupling::HfReject ? 2u :
        (c.trigger.coupling == TriggerCoupling::LfReject ? 1u : 0u);
    b.triggerBeats = static_cast<std::size_t>(TriggerEngine::pipelineLatencyBeats(c.trigger)) - b.couplingBeats;
    b.pipelineBeats = c.iserdesBeats + c.bitslipBeats + PlCalibration::kLatencyBeats + b.couplingBeats + b.triggerBeats;
    const auto filterSamples = c.trigger.coupling == TriggerCoupling::HfReject ? (kHfRejectTaps - 1) / 2 : 0;
    const auto slack = static_cast<std::size_t>(ceilDiv(
        static_cast<std::uint64_t>(c.preTriggerSlackSamples) + static_cast<unsigned>(filterSamples), b.lanesPerChannel));
    b.worstCaseRetentionBeats = b.pipelineBeats + 1 + slack;
    constexpr double nsPerBeat = 1e9 / kPlBeatHz;
    b.pipelineNs = static_cast<double>(b.pipelineBeats) * nsPerBeat;
    b.worstCaseRetentionNs = static_cast<double>(b.worstCaseRetentionBeats) * nsPerBeat;
    b.ringSlackOverflow = ceilDiv(c.ringSamples, b.lanesPerChannel) < b.worstCaseRetentionBeats;

    // One 512 x 72 SDP tile per 64-bit aggregate beat bank.
    const auto ringBeats = ceilDiv(c.ringSamples, b.lanesPerChannel);
    b.ringBram36 = ceilDiv(ringBeats, 512);
    const auto delayBeats = static_cast<std::uint64_t>(b.worstCaseRetentionBeats);
    b.delayBram36 = delayBeats > 32 ? ceilDiv(delayBeats, 512) : 0;
    const std::uint64_t triggerCost = c.trigger.kind == TriggerKind::Edge ? 0u : 240u;
    const std::uint64_t couplingCost = 180u * b.couplingBeats;
    b.fabric = {b.ringBram36 + b.delayBram36, kLvdsLanes,
                1050 + triggerCost + couplingCost + (b.delayBram36 == 0 ? 64u : 0u),
                1500 + triggerCost + couplingCost + (b.delayBram36 == 0 ? 64u : 0u)};
    b.fabricOverflow = exceeds(b.fabric.bram36, c.occupied.bram36, kXc7z020Limits.bram36) ||
        exceeds(b.fabric.dsp48, c.occupied.dsp48, kXc7z020Limits.dsp48) ||
        exceeds(b.fabric.lut, c.occupied.lut, kXc7z020Limits.lut) ||
        exceeds(b.fabric.flipFlop, c.occupied.flipFlop, kXc7z020Limits.flipFlop);

    const auto pixels = static_cast<std::uint64_t>(c.width) * c.height;
    const auto videoFrame = pixels * static_cast<unsigned>(c.format);
    b.dmaBurstBytesPerSecond = kPlBeatHz * kLvdsLanes * static_cast<double>(c.dmaBytesPerSample) /
        static_cast<double>(c.dmaDecimation);
    b.dmaBytesPerSecond = b.dmaBurstBytesPerSecond * c.dmaDuty;
    b.hpEffectiveBytesPerSecond = kPlBeatHz * 8.0 * c.hpEfficiency;
    b.psReadBytesPerSecond = c.psReadBytesPerFrame * c.psFramesPerSecond;
    b.psWriteBytesPerSecond = c.psWriteBytesPerFrame * c.psFramesPerSecond;
    b.scanoutBytesPerSecond = static_cast<double>(videoFrame) * c.refreshHz;
    const double other = b.psReadBytesPerSecond + b.psWriteBytesPerSecond + b.scanoutBytesPerSecond;
    b.totalBytesPerSecond = other + b.dmaBytesPerSecond;
    b.burstTotalBytesPerSecond = other + (c.dmaDuty > 0.0 ? b.dmaBurstBytesPerSecond : 0.0);
    b.ddrOverflow = b.totalBytesPerSecond > c.ddrEffectiveBytesPerSecond;
    b.ddrBurstOverflow = b.burstTotalBytesPerSecond > c.ddrEffectiveBytesPerSecond;
    b.hpBurstOverflow = c.dmaDuty > 0.0 && b.dmaBurstBytesPerSecond > b.hpEffectiveBytesPerSecond;

    const auto records = static_cast<std::uint64_t>(c.recordSamples) * b.channels;
    const bool pair = c.acquisition == AcquisitionMode::Envelope || c.acquisition == AcquisitionMode::PeakDetect;
    b.recordBytes = records * (pair ? 4u : (c.acquisition == AcquisitionMode::Average ? 6u : 2u));
    b.fftBytes = c.fftSize == 0 ? 0 : static_cast<std::uint64_t>(c.fftSize) *
        (c.doubleFft ? 16u : 8u) + (static_cast<std::uint64_t>(c.fftSize) / 2 + 1) * sizeof(float);
    b.displayBytes = videoFrame * c.framebuffers + static_cast<std::uint64_t>(c.width) *
        (sizeof(DisplayColumn) + sizeof(float)) * b.channels;
    b.persistenceBytes = c.enablePersistence ? pixels * sizeof(std::uint16_t) * b.channels : 0;
    b.ramBytes = b.recordBytes + b.fftBytes + b.displayBytes + b.persistenceBytes;
    b.ramOverflow = b.ramBytes > kDdrBytes;
    b.cpuFractionOfOneCore = c.psCyclesPerFrame * c.psFramesPerSecond / kCpuHz;
    b.cpuOverflow = b.cpuFractionOfOneCore > 1.0;
    return b;
}

} // namespace freescope::dsp
