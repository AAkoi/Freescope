#include "acquisition.hpp"

#include <algorithm>
#include <cmath>

namespace freescope::dsp {
namespace {

double kernel(double x)
{
    return x == 0.0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
}

double interpolated(Span<const std::int8_t> s, std::size_t left, double u, CrossingInterpolation method)
{
    if(method == CrossingInterpolation::Sinc && left >= 3 && s.size - left >= 5) {
        double sum = 0.0;
        double weight = 0.0;
        for(int k = -3; k <= 4; ++k) {
            const double d = u - static_cast<double>(k);
            const double w = kernel(d) * kernel(d / 4.0);
            sum += w * s[left - 3 + static_cast<std::size_t>(k + 3)];
            weight += w;
        }
        return sum / weight;
    }
    const double b = s[left];
    const double c = s[left + 1];
    if(method == CrossingInterpolation::Cubic && left > 0 && s.size - left >= 3) {
        const double a = s[left - 1];
        const double d = s[left + 2];
        return b + 0.5 * u * ((c - a) + u * ((2.0*a - 5.0*b + 4.0*c - d) + u * (3.0*(b - c) + d - a)));
    }
    return b + (c - b) * u;
}

SampleIndex addPositive(SampleIndex index, SampleIndex amount)
{
    constexpr SampleIndex max = INT64_MAX;
    return index > max - amount ? max : index + amount;
}

} // namespace

TriggerAlignment refineTrigger(Span<const std::int8_t> samples, SampleIndex firstSample,
                               SampleIndex coarseIndex, double level, bool rising,
                               TriggerCoupling coupling, CrossingInterpolation method)
{
    const bool hf = coupling == TriggerCoupling::HfReject;
    const double expected = hf ? -0.5 : 0.0;
    TriggerAlignment result{expected, false};
    if(coupling == TriggerCoupling::LfReject || samples.size < 2 || samples.data == nullptr) {
        return result;
    }
    double closest = 1e300;
    const int radius = hf ? kHfRejectTaps / 2 : 1;
    for(int shift = -radius; shift <= radius; ++shift) {
        const SampleIndex index = coarseIndex + shift - firstSample;
        if(index < 1 || static_cast<std::uint64_t>(index) >= samples.size) continue;
        const auto right = static_cast<std::size_t>(index);
        const double a = samples[right - 1];
        const double b = samples[right];
        if(!(rising ? a < level && b >= level : a > level && b <= level)) continue;
        double u = (level - a) / (b - a);
        if(method != CrossingInterpolation::Linear && u < 1.0) {
            double lo = 0.0;
            double hi = 1.0;
            for(int i = 0; i < 20; ++i) {
                u = (lo + hi) * 0.5;
                if((interpolated(samples, right - 1, u, method) < level) == rising) lo = u;
                else hi = u;
            }
            u = (lo + hi) * 0.5;
        }
        const double offset = static_cast<double>(shift - 1) + u;
        const double distance = std::fabs(offset - expected);
        if(distance < closest) {
            closest = distance;
            result = {offset, true};
        }
    }
    return result;
}

bool AcquisitionEngine::configure(const AcquisitionConfig& config, const AcquisitionBuffers& buffers,
                                  const TriggerConfig& trigger, std::size_t triggerChannel,
                                  std::size_t channels, std::size_t lanes, double sampleRateHz,
                                  const std::array<VoltScale, kMaxChannels>& scale, int inputLatencyBeats)
{
    if(channels == 0 || channels > kMaxChannels || triggerChannel >= channels || lanes == 0 || lanes > 8 ||
       !std::isfinite(sampleRateHz) || sampleRateHz <= 0.0 || inputLatencyBeats < 0 || inputLatencyBeats > 1024 ||
       config.points == 0 || config.decimation == 0 || config.points > INT32_MAX / config.decimation ||
       config.preTriggerSamples > INT32_MAX || config.horizontalOffsetSamples < -INT32_MAX ||
       config.horizontalOffsetSamples > INT32_MAX || config.holdoffSamples < 0 ||
       config.autoTimeoutSamples < 0 ||
       (config.acquisition == AcquisitionMode::Average && (config.averageFrames < 2 || config.averageFrames > 256))) {
        return false;
    }
    const auto window = static_cast<SampleIndex>(config.points * config.decimation);
    const auto offset = config.horizontalOffsetSamples - static_cast<SampleIndex>(config.preTriggerSamples);
    const auto horizon = static_cast<SampleIndex>((TriggerEngine::pipelineLatencyBeats(trigger) + 1) * static_cast<int>(lanes)) +
        (trigger.coupling == TriggerCoupling::HfReject ? (kHfRejectTaps - 1) / 2 : 0);
    // Keep the prehistory through trigger visibility and keep the raw crossing neighborhood
    // even when the displayed window is displaced well after the trigger.
    const auto depth = std::max(horizon, offset + window) - std::min<SampleIndex>(-9, offset) + 10;
    if(static_cast<std::uint64_t>(depth) > SIZE_MAX) return false;
    for(std::size_t ch = 0; ch < channels; ++ch) {
        if(buffers.ring[ch].size < static_cast<std::size_t>(depth) || !buffers.ring[ch].data ||
           buffers.primary[ch].size < config.points || !buffers.primary[ch].data ||
           ((config.acquisition == AcquisitionMode::PeakDetect || config.acquisition == AcquisitionMode::Envelope) &&
            (buffers.maximum[ch].size < config.points || !buffers.maximum[ch].data)) ||
           (config.acquisition == AcquisitionMode::Average &&
            (buffers.sum[ch].size < config.points || !buffers.sum[ch].data))) return false;
    }

    config_ = config;
    buffers_ = buffers;
    trigger_.configure(trigger, lanes);
    channels_ = channels;
    triggerChannel_ = triggerChannel;
    ringDepth_ = static_cast<std::size_t>(depth);
    inputLatency_ = static_cast<SampleIndex>(inputLatencyBeats) * static_cast<SampleIndex>(lanes);
    horizon_ = horizon;
    window_ = window;
    offset_ = offset;
    next_ = 0;
    frames_ = 0;
    record_ = {};
    record_.channels = channels;
    record_.sampleRateHz = sampleRateHz;
    record_.scale = scale;
    record_.decimation = config.decimation;
    record_.mode = config.acquisition;
    arm(config.capture);
    return true;
}

SampleIndex AcquisitionEngine::earliestAnchor() const
{
    return std::max<SampleIndex>(0, -offset_);
}

void AcquisitionEngine::arm(CaptureMode mode)
{
    mode_ = mode;
    pendingCapture_ = false;
    forcePending_ = mode == CaptureMode::Force;
    eligible_ = std::max(next_, earliestAnchor());
    autoAt_ = addPositive(eligible_, config_.autoTimeoutSamples);
}

void AcquisitionEngine::force()
{
    if(channels_ == 0) return;
    if(mode_ == CaptureMode::Stop) arm(CaptureMode::Force);
    else forcePending_ = true;
}

void AcquisitionEngine::clearAggregation()
{
    frames_ = 0;
}

void AcquisitionEngine::accept(TriggerEvent event, TriggerOrigin origin)
{
    pending_ = event;
    origin_ = origin;
    pendingCapture_ = true;
    eligible_ = addPositive(event.index, std::max<SampleIndex>(1, config_.holdoffSamples));
}

std::int8_t AcquisitionEngine::sample(std::size_t channel, SampleIndex index) const
{
    return buffers_.ring[channel][static_cast<std::size_t>(static_cast<std::uint64_t>(index) % ringDepth_)];
}

bool AcquisitionEngine::publish(SampleIndex current)
{
    const auto start = pending_.index + offset_;
    if(current < start + window_ - 1) return false;
    if(origin_ == TriggerOrigin::Digital && current < pending_.index + 8) return false;

    TriggerAlignment alignment;
    const auto& triggerConfig = trigger_.config();
    if(origin_ == TriggerOrigin::Digital && triggerConfig.kind == TriggerKind::Edge) {
        std::int8_t raw[18]{};
        const auto low = std::max<SampleIndex>(0, pending_.index - 9);
        const auto high = std::min(current, pending_.index + 8);
        for(auto n = low; n <= high; ++n) raw[static_cast<std::size_t>(n - low)] = sample(triggerChannel_, n);
        alignment = refineTrigger({raw, static_cast<std::size_t>(high - low + 1)}, low, pending_.index,
                                  triggerConfig.levelCode, pending_.rising, triggerConfig.coupling, config_.interpolation);
    }
    const bool average = config_.acquisition == AcquisitionMode::Average;
    const bool envelope = config_.acquisition == AcquisitionMode::Envelope;
    const bool peak = config_.acquisition == AcquisitionMode::PeakDetect;
    const bool highRes = config_.acquisition == AcquisitionMode::HighRes;
    if(average && frames_ == config_.averageFrames) frames_ = 0;
    const auto stride = static_cast<SampleIndex>(config_.decimation);
    for(std::size_t ch = 0; ch < channels_; ++ch) {
        auto n = start;
        auto minOut = buffers_.primary[ch];
        auto maxOut = buffers_.maximum[ch];
        for(std::size_t p = 0; p < config_.points; ++p, n += stride) {
            const auto first = sample(ch, n);
            const auto q = static_cast<std::int16_t>(first * kQ88One);
            if(average) {
                auto& sum = buffers_.sum[ch][p];
                sum = frames_ == 0 ? q : sum + q;
                if(frames_ + 1 == config_.averageFrames)
                    minOut[p] = static_cast<std::int16_t>(roundDiv(sum, static_cast<SampleIndex>(config_.averageFrames)));
            }
            else if(highRes) {
                std::int64_t sum = first;
                for(SampleIndex i = 1; i < stride; ++i) sum += sample(ch, n + i);
                minOut[p] = static_cast<std::int16_t>(roundDiv(sum * kQ88One, stride));
            }
            else if(peak || envelope) {
                auto lo = first;
                auto hi = first;
                for(SampleIndex i = 1; i < stride; ++i) {
                    const auto value = sample(ch, n + i);
                    lo = std::min(lo, value);
                    hi = std::max(hi, value);
                }
                const auto qlo = static_cast<std::int16_t>(lo * kQ88One);
                const auto qhi = static_cast<std::int16_t>(hi * kQ88One);
                minOut[p] = envelope && frames_ > 0 ? std::min(minOut[p], qlo) : qlo;
                maxOut[p] = envelope && frames_ > 0 ? std::max(maxOut[p], qhi) : qhi;
            }
            else minOut[p] = q;
        }
    }

    pendingCapture_ = false;
    autoAt_ = addPositive(std::max(current + 1, eligible_), config_.autoTimeoutSamples);
    if(frames_ < SIZE_MAX) ++frames_;
    if(average && frames_ < config_.averageFrames) return false;
    if(mode_ == CaptureMode::Force || mode_ == CaptureMode::Single) mode_ = CaptureMode::Stop;
    for(std::size_t ch = 0; ch < channels_; ++ch) {
        record_.primary[ch] = {buffers_.primary[ch].data, config_.points};
        if(peak || envelope) record_.maximum[ch] = {buffers_.maximum[ch].data, config_.points};
    }
    record_.firstSample = start;
    record_.trigger = pending_;
    record_.origin = origin_;
    record_.alignment = alignment;
    record_.triggerTimeSeconds = (static_cast<double>(pending_.index) + alignment.subSampleOffset) / record_.sampleRateHz;
    record_.combinedFrames = average || envelope ? frames_ : 1;
    ++record_.revision;
    return true;
}

std::size_t AcquisitionEngine::process(const std::array<Span<const std::int8_t>, kMaxChannels>& data)
{
    if(channels_ == 0) return 0;
    const auto count = data[0].size;
    for(std::size_t ch = 0; ch < channels_; ++ch) {
        if(data[ch].size != count || (count != 0 && !data[ch].data)) return 0;
    }
    std::size_t published = 0;
    for(std::size_t k = 0; k < count; ++k, ++next_) {
        const auto position = static_cast<std::size_t>(static_cast<std::uint64_t>(next_) % ringDepth_);
        for(std::size_t ch = 0; ch < channels_; ++ch) buffers_.ring[ch][position] = data[ch][k];
        const auto now = next_ + inputLatency_;
        trigger_.process(next_, &data[triggerChannel_][k], 1);

        // Forced requests take precedence. The Auto deadline waits out the event
        // visibility horizon so a real crossing on the deadline can win.
        if(forcePending_ && !pendingCapture_ && next_ >= earliestAnchor()) {
            accept({next_, now, true}, TriggerOrigin::Forced);
            forcePending_ = false;
        }
        TriggerEvent event;
        while(trigger_.peek(event) && event.visibleAt <= next_) {
            trigger_.pop(event);
            event.visibleAt += inputLatency_;
            const bool digitalArmed = mode_ != CaptureMode::Stop && mode_ != CaptureMode::Force;
            if(digitalArmed && !pendingCapture_ && event.index >= eligible_ &&
               (mode_ != CaptureMode::Auto || event.index <= autoAt_)) accept(event, TriggerOrigin::Digital);
        }
        if(!pendingCapture_ && next_ >= eligible_) {
            if(mode_ == CaptureMode::Auto && next_ >= addPositive(autoAt_, horizon_)) {
                accept({autoAt_, now, true}, TriggerOrigin::Auto);
            }
            else if(mode_ == CaptureMode::Force && !forcePending_) {
                accept({next_, now, true}, TriggerOrigin::Forced);
            }
        }
        if(pendingCapture_ && publish(next_)) ++published;
    }
    return published;
}

bool SignalPipeline::configure(const SignalPipelineConfig& config, const AcquisitionConfig& capture,
                               const AcquisitionBuffers& buffers)
{
    if((config.adc.mode != AdcMode::Single && config.adc.mode != AdcMode::Dual && config.adc.mode != AdcMode::Quad) ||
       config.oversample < 1 || config.oversample > 16) return false;
    const auto channels = channelCount(config.adc.mode);
    const auto lanes = samplesPerFrame(config.adc.mode);
    const auto rate = channelSampleRate(config.adc);
    const auto analogRate = rate * static_cast<double>(config.oversample);
    if(!std::isfinite(analogRate) || analogRate <= 0.0) return false;
    Hmcad1511Model model;
    model.configure(config.adc);
    std::array<VoltScale, kMaxChannels> scale{};
    for(std::size_t ch = 0; ch < channels; ++ch) {
        const auto& front = config.channels[ch].frontEnd;
        const auto span = front.voltsPerDivision * front.fullScaleDivisions;
        if(!std::isfinite(span) || span <= 0.0) return false;
        scale[ch] = {model.lsbVolts() * span / (2.0 * kAdcFullScaleVolts), -front.offsetVolts};
    }
    const int linkLatency = config.useLvds ? 1 : 0;
    if(!acquisition_.configure(capture, buffers, config.trigger, config.triggerChannel, channels, lanes, rate, scale,
                               PlCalibration::kLatencyBeats + linkLatency)) return false;
    adc_ = model;
    for(std::size_t ch = 0; ch < channels; ++ch) {
        source_[ch].configure(config.channels[ch].source);
        frontEnd_[ch].configure(config.channels[ch].frontEnd, analogRate);
    }
    calibration_.configure(config.adc.mode, config.adc.twosComplement, config.calibration);
    link_.configure(config.skew);
    receiver_.configure(config.align);
    oversample_ = config.oversample;
    useLvds_ = config.useLvds;
    generated_ = 0;
    configured_ = true;
    return true;
}

std::size_t SignalPipeline::processBeats(std::size_t beats)
{
    if(!configured_) return 0;
    const auto mode = adc_.config().mode;
    const auto channels = adc_.channels();
    const auto lanes = samplesPerFrame(mode);
    const auto points = lanes * oversample_;
    const auto os = static_cast<SampleIndex>(oversample_);
    std::size_t published = 0;
    for(std::size_t beat = 0; beat < beats; ++beat) {
        std::uint8_t raw[kMaxChannels][kLvdsLanes]{};
        std::int8_t codes[kMaxChannels][kLvdsLanes]{};
        for(std::size_t ch = 0; ch < channels; ++ch) {
            double grid[kLvdsLanes * 16 + 2];
            auto& front = frontEnd_[ch];
            if(generated_ == 0) front.process(source_[ch], -1, points + 2, grid);
            else {
                grid[0] = tail_[ch][0];
                grid[1] = tail_[ch][1];
                front.process(source_[ch], generated_ * os + 1, points, grid + 2);
            }
            tail_[ch] = {grid[points], grid[points + 1]};
            adc_.convert(ch, generated_, grid + 1, oversample_, 1.0 / front.analogRateHz(), lanes, raw[ch]);
        }
        auto first = generated_;
        generated_ += static_cast<SampleIndex>(lanes);
        if(useLvds_) {
            const std::uint8_t* input[kMaxChannels]{raw[0], raw[1], raw[2], raw[3]};
            std::uint8_t* output[kMaxChannels]{raw[0], raw[1], raw[2], raw[3]};
            LvdsFrame packed, wire, decoded;
            packFrames(mode, input, 1, &packed);
            link_.transmit(&packed, 1, &wire);
            receiver_.receive(&wire, 1, &decoded);
            if(first == 0) continue;
            first -= static_cast<SampleIndex>(lanes);
            unpackFrames(mode, &decoded, 1, output);
        }
        std::array<Span<const std::int8_t>, kMaxChannels> spans{};
        for(std::size_t ch = 0; ch < channels; ++ch) {
            calibration_.process(ch, first, raw[ch], lanes, codes[ch]);
            spans[ch] = {codes[ch], lanes};
        }
        published += acquisition_.process(spans);
    }
    return published;
}

} // namespace freescope::dsp
