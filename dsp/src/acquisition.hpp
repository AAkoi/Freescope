#pragma once

#include "analog_source.hpp"
#include "front_end.hpp"
#include "pl_calibration.hpp"
#include "trigger_engine.hpp"

namespace freescope::dsp {

enum class AcquisitionMode : std::uint8_t { Sample, PeakDetect, HighRes, Average, Envelope };
enum class CaptureMode : std::uint8_t { Auto, Normal, Single, Force, Stop };
enum class TriggerOrigin : std::uint8_t { Digital, Auto, Forced };
enum class CrossingInterpolation : std::uint8_t { Linear, Cubic, Sinc };

struct AcquisitionConfig {
    AcquisitionMode acquisition = AcquisitionMode::Sample;
    CaptureMode capture = CaptureMode::Auto;
    std::size_t points = 1024;
    std::size_t decimation = 1;
    std::size_t averageFrames = 2;
    std::size_t preTriggerSamples = 512;
    SampleIndex horizontalOffsetSamples = 0; // Positive moves the window later.
    SampleIndex holdoffSamples = 0;
    SampleIndex autoTimeoutSamples = 100000;
    CrossingInterpolation interpolation = CrossingInterpolation::Linear;
};

struct AcquisitionBuffers {
    std::array<Span<std::int8_t>, kMaxChannels> ring{};
    std::array<Span<std::int16_t>, kMaxChannels> primary{};
    std::array<Span<std::int16_t>, kMaxChannels> maximum{};
    std::array<Span<std::int32_t>, kMaxChannels> sum{};
};

struct TriggerAlignment {
    double subSampleOffset = 0.0;
    bool refined = false;
};

// Code units, contiguous raw-rate data. Each crossing is bracketed, including with refinement.
TriggerAlignment refineTrigger(Span<const std::int8_t> samples, SampleIndex firstSample,
                               SampleIndex coarseIndex, double level, bool rising,
                               TriggerCoupling coupling, CrossingInterpolation method);

struct CapturedRecord {
    std::array<Span<const std::int16_t>, kMaxChannels> primary{};
    std::array<Span<const std::int16_t>, kMaxChannels> maximum{};
    std::array<VoltScale, kMaxChannels> scale{};
    std::size_t channels = 0;
    std::size_t decimation = 1;
    double sampleRateHz = 0.0; // Raw per-channel rate.
    SampleIndex firstSample = 0;
    TriggerEvent trigger{};
    TriggerOrigin origin = TriggerOrigin::Digital;
    TriggerAlignment alignment{};
    double triggerTimeSeconds = 0.0;
    std::uint64_t revision = 0;
    std::size_t combinedFrames = 0;
    AcquisitionMode mode = AcquisitionMode::Sample;
};

class AcquisitionEngine {
public:
    bool configure(const AcquisitionConfig& config, const AcquisitionBuffers& buffers,
                   const TriggerConfig& trigger, std::size_t triggerChannel,
                   std::size_t channels, std::size_t samplesPerBeat, double sampleRateHz,
                   const std::array<VoltScale, kMaxChannels>& scale = {},
                   int inputLatencyBeats = PlCalibration::kLatencyBeats);
    void arm(CaptureMode mode);
    void force();
    void clearAggregation();
    // Starts at sample zero. All active channels share a contiguous clock.
    // Returns the number of published records. The latest view lives until the next publication.
    std::size_t process(const std::array<Span<const std::int8_t>, kMaxChannels>& data);
    const CapturedRecord& record() const { return record_; }
    CaptureMode mode() const { return mode_; }
    const TriggerEngine& trigger() const { return trigger_; }
    std::size_t requiredRingSamples() const { return ringDepth_; }

private:
    void accept(TriggerEvent event, TriggerOrigin origin);
    bool publish(SampleIndex current);
    std::int8_t sample(std::size_t channel, SampleIndex index) const;
    SampleIndex earliestAnchor() const;

    AcquisitionConfig config_;
    AcquisitionBuffers buffers_;
    TriggerEngine trigger_;
    CapturedRecord record_;
    TriggerEvent pending_{};
    TriggerOrigin origin_ = TriggerOrigin::Digital;
    CaptureMode mode_ = CaptureMode::Stop;
    std::size_t triggerChannel_ = 0;
    std::size_t channels_ = 0;
    std::size_t ringDepth_ = 0;
    std::size_t frames_ = 0;
    SampleIndex next_ = 0;
    SampleIndex offset_ = 0;
    SampleIndex window_ = 0;
    SampleIndex inputLatency_ = 0;
    SampleIndex horizon_ = 0;
    SampleIndex eligible_ = 0;
    SampleIndex autoAt_ = 0;
    bool pendingCapture_ = false;
    bool forcePending_ = false;
};

struct SimulatedFrontEndChannel {
    SourceConfig source;
    FrontEndConfig frontEnd;
};

struct SignalPipelineConfig {
    AdcConfig adc;
    std::array<SimulatedFrontEndChannel, kMaxChannels> channels{};
    CalibrationTable calibration;
    TriggerConfig trigger;
    std::size_t triggerChannel = 0;
    std::size_t oversample = 4; // 1..16, per channel.
    bool useLvds = false;
    std::array<LvdsLaneSkew, kLvdsLanes> skew{};
    std::array<LvdsLaneAlign, kLvdsLanes> align{};
};

class SignalPipeline {
public:
    bool configure(const SignalPipelineConfig& config, const AcquisitionConfig& capture,
                   const AcquisitionBuffers& buffers);
    std::size_t processBeats(std::size_t beats);
    AcquisitionEngine& acquisition() { return acquisition_; }
    const AcquisitionEngine& acquisition() const { return acquisition_; }
private:
    std::array<AnalogSource, kMaxChannels> source_{};
    std::array<FrontEnd, kMaxChannels> frontEnd_{};
    Hmcad1511Model adc_;
    LvdsLink link_;
    LvdsReceiver receiver_;
    PlCalibration calibration_;
    AcquisitionEngine acquisition_;
    SampleIndex generated_ = 0;
    std::size_t oversample_ = 4;
    std::array<std::array<double, 2>, kMaxChannels> tail_{};
    bool useLvds_ = false;
    bool configured_ = false;
};

} // namespace freescope::dsp
