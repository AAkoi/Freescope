#pragma once

/*
 * Analog front end between the BNC and the HMCAD1511 input:
 *   source + input noise -> AC coupling -> offset -> gain -> bandwidth filter -> clamp
 * The output is the differential ADC input voltage on an oversampled time grid.
 * Filters are bilinear biquads; Bessel4 approximates a scope's Gaussian-like
 * step response (no ringing), Butterworth4 shows the overshoot of a sharper roll-off.
 */

#include "analog_source.hpp"
#include "fsdsp_rng.hpp"
#include "fsdsp_types.hpp"

namespace freescope::dsp {

enum class FilterType : std::uint8_t { None, Butterworth2, Butterworth4, Bessel4 };

/* HMCAD1511 differential full scale is 2 Vpp, i.e. +-1 V, at coarse gain 1x. */
constexpr double kAdcFullScaleVolts = 1.0;

struct FrontEndConfig {
    double voltsPerDivision = 0.1;
    double fullScaleDivisions = 10.0;   /* ADC -FS..+FS spans this many divisions */
    double offsetVolts = 0.0;           /* scope Offset: added before the gain */
    bool acCoupled = false;
    double acCornerHz = 10.0;
    FilterType filter = FilterType::Bessel4;
    double bandwidthHz = 200e6;
    double inputNoiseRmsVolts = 0.0;    /* probe-tip referred, within the filter bandwidth */
    double gainError = 0.0;             /* fractional, unknown to the software scale */
    double offsetErrorVolts = 0.0;      /* at the ADC input */
    double clampAdcVolts = 1.25;        /* overdrive clamp at the ADC input */
    std::uint64_t seed = 7;
};

class Biquad {
public:
    static Biquad lowpass(double cutoffHz, double q, double sampleRateHz);
    double powerGain(double cosFrequency) const;

    double process(double x)
    {
        const double y = b0_ * x + z1_;
        z1_ = b1_ * x - a1_ * y + z2_;
        z2_ = b2_ * x - a2_ * y;
        return y;
    }
    void reset() { z1_ = z2_ = 0.0; }
    /* Steady state for a constant input (unity DC gain). */
    void prime(double x)
    {
        z1_ = x - b0_ * x;
        z2_ = (b2_ - a2_) * x;
    }

private:
    double b0_ = 1.0, b1_ = 0.0, b2_ = 0.0, a1_ = 0.0, a2_ = 0.0;
    double z1_ = 0.0, z2_ = 0.0;
};

class FrontEnd {
public:
    void configure(const FrontEndConfig& config, double analogRateHz);
    const FrontEndConfig& config() const { return config_; }

    double nominalGain() const { return nominalGain_; }   /* probe-tip volts -> ADC volts */
    double analogRateHz() const { return rate_; }
    bool filterActive() const { return stageCount_ > 0; }
    double settleSeconds() const;

    void reset();
    /* Point k is at time (firstPoint + k) / analogRateHz. Points must be requested contiguously. */
    void process(const AnalogSource& source, SampleIndex firstPoint, std::size_t count, double* out);

private:
    FrontEndConfig config_;
    double rate_ = 4e9;
    double nominalGain_ = 2.0;
    double gain_ = 2.0;
    double noiseScale_ = 0.0;
    double acAlpha_ = 1.0;
    double acPrevIn_ = 0.0;
    double acPrevOut_ = 0.0;
    bool primed_ = false;
    Biquad stages_[2];
    int stageCount_ = 0;
    Rng rng_;
};

} // namespace freescope::dsp
