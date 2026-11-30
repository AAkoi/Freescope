#pragma once

/*
 * PL per-core offset/gain correction (bit-accurate golden model) and the PS
 * algorithms that estimate it: per-core statistics and IEEE 1057 sine fits.
 *
 * RTL mapping per sample lane:
 *   t = code*16 - offsetQ4          (Q.4, 13 bit)
 *   p = t * gainQ14                 (DSP48 25x18, Q.18)
 *   y = sat8((p + 2^17) >> 18)      (round half up, saturate)
 * Latency 3 beats.  Rounding back to 8 bits adds up to 0.5 LSB of DNL where
 * the gain differs from 1; keep |gain-1| small (the ADC fine gain register
 * should absorb the coarse part).
 */

#include "hmcad1511.hpp"

#include <array>

namespace freescope::dsp {

struct CoreCalibration {
    std::int16_t offsetQ4 = 0;      /* 1/16 LSB */
    std::uint16_t gainQ14 = 16384;  /* 1.0 = 16384 */
};

struct CalibrationTable {
    std::array<CoreCalibration, kAdcCores> core{};
    bool isIdentity() const;
};

class PlCalibration {
public:
    static constexpr int kLatencyBeats = 3;

    void configure(AdcMode mode, bool twosComplement, const CalibrationTable& table);
    void process(std::size_t channel, SampleIndex n0, const std::uint8_t* raw, std::size_t count,
                 std::int8_t* out) const;

    static std::int8_t correct(int code, const CoreCalibration& calibration)
    {
        const std::int32_t t = clampValue(code, kCodeMin, kCodeMax) * 16 - calibration.offsetQ4;
        const std::int64_t p = static_cast<std::int64_t>(t) * calibration.gainQ14;
        return saturateCode(static_cast<std::int32_t>(roundDiv(p, 1 << 18)));
    }

private:
    AdcMode mode_ = AdcMode::Single;
    bool twos_ = false;
    bool identity_ = true;
    CalibrationTable table_;
};

/* Estimate offset (mean) and gain (AC rms relative to the core average) per core.
 * Feed a record of a sine or a grounded input (offset only). */
CalibrationTable estimateOffsetGain(AdcMode mode, std::size_t channel, const std::uint8_t* raw,
                                    std::size_t count, bool twosComplement, bool estimateGain);

struct SineFit {
    double amplitude = 0.0;
    double phaseRadians = 0.0;     /* x[n] = A cos(w n + phase) + offset */
    double offset = 0.0;
    double cyclesPerSample = 0.0;
    double residualRms = 0.0;
    bool ok = false;
};

/* 3-parameter least-squares fit at a known frequency over x[start + k*stride]
 * (time index = start + k*stride). */
SineFit fitSine3(const double* x, std::size_t count, std::size_t start, std::size_t stride, double cyclesPerSample);

/* 4-parameter fit (frequency refined by Gauss-Newton). */
SineFit fitSine4(const double* x, std::size_t count, double cyclesPerSampleGuess, int iterations = 8);

/* ENOB from a fit residual and the ADC full scale in the same units (codes: 256). */
double effectiveBits(const SineFit& fit, double fullScaleRange);

/* Single-bin DFT amplitude at an arbitrary frequency (use coherent frequencies). */
double toneAmplitude(const double* x, std::size_t count, double cyclesPerSample);

/* Per-core sampling-time skew from one sine record (single mode, 4 cores).
 * Returns skew in samples relative to the core average. */
std::array<double, kAdcCores> estimateCoreSkew(const double* x, std::size_t count, double cyclesPerSample);

} // namespace freescope::dsp
