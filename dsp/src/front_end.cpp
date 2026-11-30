#include "front_end.hpp"

#include <cmath>

namespace freescope::dsp {

Biquad Biquad::lowpass(double cutoffHz, double q, double sampleRateHz)
{
    /* RBJ cookbook low-pass: bilinear transform with pre-warping. */
    const double w0 = kTwoPi * cutoffHz / sampleRateHz;
    const double halfSin = std::sin(0.5 * w0);
    const double cosW = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    Biquad filter;
    filter.b0_ = halfSin * halfSin / a0;
    filter.b1_ = 2.0 * filter.b0_;
    filter.b2_ = filter.b0_;
    filter.a1_ = -2.0 * cosW / a0;
    filter.a2_ = (1.0 - alpha) / a0;
    return filter;
}

double Biquad::powerGain(double cosine) const
{
    const double numerator = b1_ + 2.0 * b0_ * cosine;
    const double real = 4.0 * b0_ + (1.0 + a2_) * (cosine - 1.0);
    const double imagSquared = (1.0 - a2_) * (1.0 - a2_) * (1.0 - cosine * cosine);
    return numerator * numerator / (real * real + imagSquared);
}

void FrontEnd::configure(const FrontEndConfig& config, double analogRateHz)
{
    config_ = config;
    rate_ = std::isfinite(analogRateHz) && analogRateHz > 0.0 ? analogRateHz : 4e9;
    const double span = config_.voltsPerDivision * config_.fullScaleDivisions;
    nominalGain_ = span > 0.0 ? 2.0 * kAdcFullScaleVolts / span : 1.0;
    gain_ = nominalGain_ * (1.0 + config_.gainError);
    acAlpha_ = 1.0 / (1.0 + kTwoPi * clampValue(config_.acCornerHz, 0.0, rate_) / rate_);

    stageCount_ = 0;
    const double fc = config_.bandwidthHz;
    if(fc > 0.0 && fc < 0.45 * rate_) {
        switch(config_.filter) {
            case FilterType::Butterworth2:
                stages_[0] = Biquad::lowpass(fc, 0.70710678, rate_);
                stageCount_ = 1;
                break;
            case FilterType::Butterworth4:
                stages_[0] = Biquad::lowpass(fc, 0.54119610, rate_);
                stages_[1] = Biquad::lowpass(fc, 1.30656296, rate_);
                stageCount_ = 2;
                break;
            case FilterType::Bessel4: {
                /* Scale the prewarped poles so both sections share the target -3 dB point. */
                const double warped = std::tan(kPi * fc / rate_);
                const double toHz = rate_ / kPi;
                stages_[0] = Biquad::lowpass(toHz * std::atan(warped * 1.43017155999), 0.521934581669, rate_);
                stages_[1] = Biquad::lowpass(toHz * std::atan(warped * 1.60335751622), 0.805538281843, rate_);
                stageCount_ = 2;
                break;
            }
            case FilterType::None:
                break;
        }
    }
    /* White noise on the oversampled grid spans rate/2; scale so the rms
     * after the filter matches the configured in-band value. */
    noiseScale_ = config_.inputNoiseRmsVolts;
    if(stageCount_ > 0 && noiseScale_ > 0.0) {
        /* Integrate the digital response, with a denser grid near narrow cutoffs.
         * x = tan(w/2) maps the bilinear frequency variable back to the analog prototype. */
        constexpr int points = 512;
        const double warped = std::tan(kPi * fc / rate_);
        double power = 0.0;
        for(int i = 0; i < points; ++i) {
            const double t = kPi * 0.5 * (i + 0.5) / points;
            const double a = std::cos(t);
            const double b = warped * std::sin(t);
            const double norm = a * a + b * b;
            const double cosine = (a * a - b * b) / norm;
            double response = warped / norm;
            if(config_.acCoupled) {
                const double delta = 1.0 - cosine;
                const double beta = 1.0 - acAlpha_;
                response *= (2.0 * acAlpha_ * acAlpha_ * delta) / (beta * beta + 2.0 * acAlpha_ * delta);
            }
            for(int s = 0; s < stageCount_; ++s) response *= stages_[s].powerGain(cosine);
            power += response;
        }
        if(power > 0.0 && std::isfinite(power)) noiseScale_ *= std::sqrt(points / power);
    }
    reset();
}

double FrontEnd::settleSeconds() const
{
    return stageCount_ > 0 ? 16.0 / config_.bandwidthHz : 0.0;
}

void FrontEnd::reset()
{
    for(auto& stage : stages_) {
        stage.reset();
    }
    rng_.reseed(config_.seed);
    primed_ = false;
}

void FrontEnd::process(const AnalogSource& source, SampleIndex firstPoint, std::size_t count, double* out)
{
    const double dt = 1.0 / rate_;
    for(std::size_t k = 0; k < count; ++k) {
        const double t = static_cast<double>(firstPoint + static_cast<SampleIndex>(k)) * dt;
        double v = source.voltage(t);
        if(noiseScale_ > 0.0) {
            v += noiseScale_ * rng_.gaussian();
        }
        if(config_.acCoupled) {
            if(!primed_) {
                /* Start the high-pass in steady state: the DC component is already blocked. */
                acPrevIn_ = v;
                acPrevOut_ = v - source.meanVolts();
            }
            const double y = acAlpha_ * (acPrevOut_ + v - acPrevIn_);
            acPrevIn_ = v;
            acPrevOut_ = y;
            v = y;
        }
        v = (v + config_.offsetVolts) * gain_ + config_.offsetErrorVolts;
        if(!primed_) {
            for(int s = 0; s < stageCount_; ++s) {
                stages_[s].prime(v);
            }
            primed_ = true;
        }
        for(int s = 0; s < stageCount_; ++s) {
            v = stages_[s].process(v);
        }
        out[k] = clampValue(v, -config_.clampAdcVolts, config_.clampAdcVolts);
    }
}

} // namespace freescope::dsp
