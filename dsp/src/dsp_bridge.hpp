#pragma once

#include "acquisition.hpp"
#include "measurements.hpp"
#include "spectrum.hpp"

namespace freescope::dsp {

// Borrowed storage. Keep the acquisition/DMA slot and FFT buffers alive while reading.
struct CapturedRecordView {
    WaveformView waveform;
    Span<const std::int16_t> maximum;
    SampleIndex firstSample = 0;
    std::size_t decimation = 1;
    TriggerEvent trigger{};
    TriggerOrigin origin = TriggerOrigin::Digital;
    TriggerAlignment alignment{};
    double triggerTimeSeconds = 0.0;
    std::uint64_t revision = 0;
    std::size_t combinedFrames = 0;
    AcquisitionMode mode = AcquisitionMode::Sample;

    double triggerPosition() const
    {
        const double center = mode == AcquisitionMode::HighRes ? 0.5 * static_cast<double>(decimation - 1) : 0.0;
        return (static_cast<double>(trigger.index - firstSample) + alignment.subSampleOffset - center) /
            static_cast<double>(decimation);
    }
};

inline CapturedRecordView captureView(const CapturedRecord& r, std::size_t channel)
{
    if(channel >= r.channels || channel >= kMaxChannels || r.revision == 0 ||
       !(r.sampleRateHz > 0.0) || r.decimation == 0) return {};
    const double center = r.mode == AcquisitionMode::HighRes ? 0.5 * static_cast<double>(r.decimation - 1) : 0.0;
    return {{r.primary[channel], r.scale[channel], static_cast<double>(r.decimation) / r.sampleRateHz,
             (static_cast<double>(r.firstSample) + center) / r.sampleRateHz},
            r.maximum[channel], r.firstSample, r.decimation, r.trigger, r.origin,
            r.alignment, r.triggerTimeSeconds, r.revision, r.combinedFrames, r.mode};
}

struct DspChannelSnapshot {
    CapturedRecordView capture;
    Measurements measurements;
    SpectrumView spectrum;
    SpectralMetrics spectral;
};

struct DspFrameBundle {
    std::array<DspChannelSnapshot, kMaxChannels> channels{};
    std::size_t channelCount = 0;
    std::uint64_t revision = 0;
};

} // namespace freescope::dsp
