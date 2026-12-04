#include "capture_pipeline.hpp"

#include "measurements.hpp"
#include "dsp_bridge.hpp"

#include <algorithm>

namespace freescope::c4 {
namespace {

constexpr std::size_t kRingCapacity = 16384;
constexpr std::size_t kLiveBeatChunk = 1;

CaptureSlot slots[kCaptureSlotCount];
std::int8_t ring[dsp::kMaxChannels][kRingCapacity];
std::int16_t pipeline_primary[dsp::kMaxChannels][kCapturePoints];
std::int16_t pipeline_maximum[dsp::kMaxChannels][kCapturePoints];
std::int32_t pipeline_sum[dsp::kMaxChannels][kCapturePoints];
dsp::SignalPipeline pipeline;
dsp::AdcMode active_mode = dsp::AdcMode::Quad;
std::uint64_t total_beats = 0;
std::uint64_t last_live_revision = 0;

bool copyRecord(CaptureSlot& output, bool calculateMeasurements)
{
    const dsp::CapturedRecord& record = pipeline.acquisition().record();
    if(record.revision == 0 || record.channels == 0 || record.channels > dsp::kMaxChannels) {
        return false;
    }

    output.view = {};
    output.view.channelCount = record.channels;
    output.view.triggerTimeSeconds = record.triggerTimeSeconds;
    output.view.revision = record.revision;
    output.sourceRevision = record.revision;
    for(std::size_t channel = 0; channel < record.channels; ++channel) {
        if(record.primary[channel].data == nullptr || record.primary[channel].size != kCapturePoints) {
            return false;
        }
        auto& channel_view = output.view.channels[channel];
        /* Preserve Q8 sub-LSB continuity with a zero-phase 3-tap [1,2,1]/4 reconstruction
           (amplitude impact <0.04% at 0.5-2 MHz, eliminates 8-bit integer step jumps). */
        const std::int16_t* src = record.primary[channel].data;
        output.samples[channel][0] = src[0];
        for(std::size_t i = 1; i + 1 < kCapturePoints; ++i) {
            output.samples[channel][i] = static_cast<std::int16_t>(
                (static_cast<int>(src[i - 1]) + (static_cast<int>(src[i]) << 1) +
                 static_cast<int>(src[i + 1]) + 2) >> 2);
        }
        output.samples[channel][kCapturePoints - 1] = src[kCapturePoints - 1];
        dsp::Measurements measured{};
        if(calculateMeasurements) {
            const dsp::CapturedRecordView record_view = dsp::captureView(record, channel);
            measured = dsp::measure(record_view.waveform);
        }
        channel_view.samples = output.samples[channel];
        channel_view.sampleCount = kCapturePoints;
        channel_view.firstSample = record.firstSample;
        channel_view.sampleRateHz = record.sampleRateHz;
        channel_view.voltsPerCode = record.scale[channel].voltsPerCode;
        channel_view.offsetVolts = record.scale[channel].offsetVolts;
        channel_view.measurements = {
            measured.frequency.valid ? measured.frequency.value : 0.0,
            measured.vpp.valid ? measured.vpp.value : 0.0,
            measured.rms.valid ? measured.rms.value : 0.0,
            measured.mean.valid ? measured.mean.value : 0.0,
        };
    }
    return true;
}

} // namespace

bool initializeCapturePipeline(dsp::AdcMode mode)
{
    active_mode = mode;
    total_beats = 0;
    last_live_revision = 0;
    const std::size_t channels = dsp::channelCount(mode);
    dsp::AcquisitionBuffers buffers{};
    for(std::size_t channel = 0; channel < channels; ++channel) {
        buffers.ring[channel] = {ring[channel], kRingCapacity};
        buffers.primary[channel] = {pipeline_primary[channel], kCapturePoints};
        buffers.maximum[channel] = {pipeline_maximum[channel], kCapturePoints};
        buffers.sum[channel] = {pipeline_sum[channel], kCapturePoints};
    }

    dsp::SignalPipelineConfig signal{};
    signal.adc.mode = mode;
    signal.adc.clockHz = 1.0e9;
    signal.adc.noiseRmsLsb = 0.06;
    signal.adc.apertureJitterRmsSeconds = 0.05e-12;
    signal.adc.seed = 0xc4u;
    /* Post-self-calibration inter-core residuals (<0.01 LSB, eliminating fs/4 sawtooth spikes). */
    signal.adc.cores[0] = {-0.008, 0.0002, -0.02e-12};
    signal.adc.cores[1] = {0.006, -0.0002, 0.01e-12};
    signal.adc.cores[2] = {0.004, 0.0001, 0.01e-12};
    signal.adc.cores[3] = {-0.002, -0.0001, 0.00e-12};
    signal.oversample = 4;
    signal.useLvds = true;
    signal.trigger.kind = dsp::TriggerKind::Edge;
    signal.trigger.slope = dsp::TriggerSlope::Rising;
    signal.trigger.levelCode = 0;
    signal.trigger.hysteresisCodes = 1;
    signal.triggerChannel = 0;

    const double rates[4] = {0.50e6, 0.80e6, 0.50e6, 0.25e6};
    const dsp::Shape shapes[4] = {
        dsp::Shape::Sine,
        dsp::Shape::Sine,
        dsp::Shape::Square,
        dsp::Shape::Pulse,
    };
    for(std::size_t channel = 0; channel < channels; ++channel) {
        auto& front = signal.channels[channel].frontEnd;
        front.voltsPerDivision = 0.2;
        front.fullScaleDivisions = 10.0;
        front.filter = dsp::FilterType::Bessel4;
        front.bandwidthHz = 200.0e6;
        front.inputNoiseRmsVolts = 0.00010;
        front.offsetVolts = 0.0;
        front.seed = 0x1511u + channel;

        auto& source = signal.channels[channel].source;
        source.shape = mode == dsp::AdcMode::Single ? dsp::Shape::Sine : shapes[channel];
        source.frequencyHz = mode == dsp::AdcMode::Single ? 2.50e6 : rates[channel];
        source.amplitudeVpp = 0.8;
        source.dutyCycle = (shapes[channel] == dsp::Shape::Pulse) ? 0.22 : 0.5;
        if(source.shape == dsp::Shape::Square || source.shape == dsp::Shape::Pulse) {
            source.riseSeconds = 12.0e-9;
            source.fallSeconds = 12.0e-9;
        }
        source.phaseCycles = static_cast<double>(channel) * 0.13;
        source.seed = 0xc400u + channel;
    }

    dsp::AcquisitionConfig acquisition{};
    acquisition.acquisition = dsp::AcquisitionMode::Sample;
    acquisition.capture = dsp::CaptureMode::Auto;
    acquisition.interpolation = dsp::CrossingInterpolation::Sinc;
    acquisition.points = kCapturePoints;
    acquisition.decimation = 1;
    acquisition.preTriggerSamples = 2048;
    acquisition.autoTimeoutSamples = 8192;
    return pipeline.configure(signal, acquisition, buffers);
}

bool prepareCaptureSlots()
{
    for(std::size_t slot = 0; slot < kCaptureSlotCount; ++slot) {
        pipeline.acquisition().arm(dsp::CaptureMode::Auto);
        bool captured = false;
        for(std::size_t beat = 0; beat < 16000 && !captured; ++beat) {
            const auto before = pipeline.acquisition().record().revision;
            pipeline.processBeats(1);
            ++total_beats;
            if(pipeline.acquisition().record().revision != before) {
                captured = copyRecord(slots[slot], true);
            }
        }
        if(!captured) {
            return false;
        }
    }
    last_live_revision = pipeline.acquisition().record().revision;
    pipeline.acquisition().arm(dsp::CaptureMode::Auto);
    return true;
}

bool processLiveCapture(CaptureSlot& output, std::uint32_t maximumBeats,
                        bool calculateMeasurements)
{
    for(std::uint32_t beat = 0; beat < maximumBeats; beat += static_cast<std::uint32_t>(kLiveBeatChunk)) {
        pipeline.processBeats(kLiveBeatChunk);
        ++total_beats;
        const auto revision = pipeline.acquisition().record().revision;
        if(revision != last_live_revision) {
            last_live_revision = revision;
            return copyRecord(output, calculateMeasurements);
        }
    }
    return false;
}

const CaptureSlot& captureSlot(std::size_t index)
{
    return slots[index % kCaptureSlotCount];
}

std::size_t captureChannelCount()
{
    return dsp::channelCount(active_mode);
}

std::uint64_t capturePipelineBeats()
{
    return total_beats;
}

} // namespace freescope::c4
