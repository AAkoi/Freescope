#include "pl_calibration.hpp"

#include <algorithm>
#include <cmath>

namespace freescope::dsp {

bool CalibrationTable::isIdentity() const
{
    for(const auto& c : core) {
        if(c.offsetQ4 != 0 || c.gainQ14 != 16384) {
            return false;
        }
    }
    return true;
}

void PlCalibration::configure(AdcMode mode, bool twosComplement, const CalibrationTable& table)
{
    mode_ = mode;
    twos_ = twosComplement;
    table_ = table;
    identity_ = table.isIdentity();
}

void PlCalibration::process(std::size_t channel, SampleIndex n0, const std::uint8_t* raw, std::size_t count,
                            std::int8_t* out) const
{
    if(identity_) {
        for(std::size_t k = 0; k < count; ++k) {
            out[k] = static_cast<std::int8_t>(Hmcad1511Model::decode(raw[k], twos_));
        }
        return;
    }
    for(std::size_t k = 0; k < count; ++k) {
        const std::size_t core = coreForSample(mode_, channel, n0 + static_cast<SampleIndex>(k));
        out[k] = correct(Hmcad1511Model::decode(raw[k], twos_), table_.core[core]);
    }
}

CalibrationTable estimateOffsetGain(AdcMode mode, std::size_t channel, const std::uint8_t* raw, std::size_t count,
                                    bool twosComplement, bool estimateGain)
{
    std::array<double, kAdcCores> sum{};
    std::array<double, kAdcCores> sumSquares{};
    std::array<double, kAdcCores> samples{};
    for(std::size_t k = 0; k < count; ++k) {
        const std::size_t core = coreForSample(mode, channel, static_cast<SampleIndex>(k));
        const double v = Hmcad1511Model::decode(raw[k], twosComplement);
        sum[core] += v;
        sumSquares[core] += v * v;
        samples[core] += 1.0;
    }
    CalibrationTable table;
    std::array<double, kAdcCores> rms{};
    double rmsSum = 0.0;
    double used = 0.0;
    for(std::size_t core = 0; core < kAdcCores; ++core) {
        if(samples[core] < 2.0) {
            continue;
        }
        const double mean = sum[core] / samples[core];
        table.core[core].offsetQ4 = static_cast<std::int16_t>(std::lround(mean * 16.0));
        rms[core] = std::sqrt(std::max(0.0, sumSquares[core] / samples[core] - mean * mean));
        rmsSum += rms[core];
        used += 1.0;
    }
    if(estimateGain && used > 0.0) {
        const double target = rmsSum / used;
        for(std::size_t core = 0; core < kAdcCores; ++core) {
            if(rms[core] > 0.0) {
                const long gain = std::lround(16384.0 * target / rms[core]);
                table.core[core].gainQ14 = static_cast<std::uint16_t>(clampValue(gain, 1L, 65535L));
            }
        }
    }
    return table;
}

namespace {

/* Solve A x = b for a small dense system (Gaussian elimination, partial pivoting). */
template <std::size_t N>
bool solve(double (&a)[N][N], double (&b)[N], double (&x)[N])
{
    for(std::size_t col = 0; col < N; ++col) {
        std::size_t pivot = col;
        for(std::size_t row = col + 1; row < N; ++row) {
            if(std::fabs(a[row][col]) > std::fabs(a[pivot][col])) {
                pivot = row;
            }
        }
        if(std::fabs(a[pivot][col]) < 1e-300) {
            return false;
        }
        if(pivot != col) {
            for(std::size_t k = 0; k < N; ++k) {
                const double t = a[col][k];
                a[col][k] = a[pivot][k];
                a[pivot][k] = t;
            }
            const double t = b[col];
            b[col] = b[pivot];
            b[pivot] = t;
        }
        for(std::size_t row = col + 1; row < N; ++row) {
            const double factor = a[row][col] / a[col][col];
            for(std::size_t k = col; k < N; ++k) {
                a[row][k] -= factor * a[col][k];
            }
            b[row] -= factor * b[col];
        }
    }
    for(std::size_t i = N; i-- > 0;) {
        double s = b[i];
        for(std::size_t k = i + 1; k < N; ++k) {
            s -= a[i][k] * x[k];
        }
        x[i] = s / a[i][i];
    }
    return true;
}

} // namespace

SineFit fitSine3(const double* x, std::size_t count, std::size_t start, std::size_t stride, double cyclesPerSample)
{
    SineFit fit;
    fit.cyclesPerSample = cyclesPerSample;
    if(x == nullptr || stride == 0 || !(cyclesPerSample > 0.0 && cyclesPerSample < 0.5)) {
        return fit;
    }
    double a[3][3] = {};
    double b[3] = {};
    std::size_t used = 0;
    for(std::size_t n = start; n < count; n += stride) {
        const double w = kTwoPi * cyclesPerSample * static_cast<double>(n);
        const double basis[3] = {std::cos(w), std::sin(w), 1.0};
        for(int i = 0; i < 3; ++i) {
            for(int j = 0; j < 3; ++j) {
                a[i][j] += basis[i] * basis[j];
            }
            b[i] += basis[i] * x[n];
        }
        ++used;
    }
    double p[3] = {};
    if(used < 4 || !solve(a, b, p)) {
        return fit;
    }
    double residual = 0.0;
    for(std::size_t n = start; n < count; n += stride) {
        const double w = kTwoPi * cyclesPerSample * static_cast<double>(n);
        const double e = x[n] - (p[0] * std::cos(w) + p[1] * std::sin(w) + p[2]);
        residual += e * e;
    }
    fit.amplitude = std::hypot(p[0], p[1]);
    fit.phaseRadians = std::atan2(-p[1], p[0]);
    fit.offset = p[2];
    fit.residualRms = std::sqrt(residual / static_cast<double>(used));
    fit.ok = true;
    return fit;
}

SineFit fitSine4(const double* x, std::size_t count, double cyclesPerSampleGuess, int iterations)
{
    SineFit fit = fitSine3(x, count, 0, 1, cyclesPerSampleGuess);
    for(int iteration = 0; iteration < iterations && fit.ok; ++iteration) {
        const double aCos = fit.amplitude * std::cos(fit.phaseRadians);
        const double aSin = -fit.amplitude * std::sin(fit.phaseRadians);
        double a[4][4] = {};
        double b[4] = {};
        for(std::size_t n = 0; n < count; ++n) {
            const double t = static_cast<double>(n);
            const double w = kTwoPi * fit.cyclesPerSample * t;
            const double c = std::cos(w);
            const double s = std::sin(w);
            const double basis[4] = {c, s, 1.0, kTwoPi * t * (-aCos * s + aSin * c)};
            for(int i = 0; i < 4; ++i) {
                for(int j = 0; j < 4; ++j) {
                    a[i][j] += basis[i] * basis[j];
                }
                b[i] += basis[i] * x[n];
            }
        }
        /* Linearised in dw: x ~ A' cos + B' sin + C + dw * d/dw(A cos + B sin). */
        double p[4] = {};
        if(!solve(a, b, p)) {
            break;
        }
        const auto next = fitSine3(x, count, 0, 1, fit.cyclesPerSample + p[3]);
        if(!next.ok || next.residualRms > fit.residualRms) {
            break;
        }
        fit = next;
        if(std::fabs(p[3]) < 1e-15) {
            break;
        }
    }
    return fit;
}

double effectiveBits(const SineFit& fit, double fullScaleRange)
{
    if(!fit.ok || fit.residualRms <= 0.0 || fullScaleRange <= 0.0) {
        return 0.0;
    }
    /* IEEE 1241: ENOB = log2(FSR / (rms_error * sqrt(12))). */
    return std::log2(fullScaleRange / (fit.residualRms * std::sqrt(12.0)));
}

double toneAmplitude(const double* x, std::size_t count, double cyclesPerSample)
{
    double re = 0.0;
    double im = 0.0;
    for(std::size_t n = 0; n < count; ++n) {
        const double w = kTwoPi * cyclesPerSample * static_cast<double>(n);
        re += x[n] * std::cos(w);
        im -= x[n] * std::sin(w);
    }
    return count > 0 ? 2.0 * std::hypot(re, im) / static_cast<double>(count) : 0.0;
}

std::array<double, kAdcCores> estimateCoreSkew(const double* x, std::size_t count, double cyclesPerSample)
{
    std::array<double, kAdcCores> skew{};
    std::array<double, kAdcCores> phase{};
    double mean = 0.0;
    for(std::size_t core = 0; core < kAdcCores; ++core) {
        const SineFit fit = fitSine3(x, count, core, kAdcCores, cyclesPerSample);
        if(!fit.ok || fit.amplitude <= 0.0) {
            return skew;
        }
        phase[core] = fit.phaseRadians;
    }
    /* Unwrap relative to core 0. */
    for(std::size_t core = 1; core < kAdcCores; ++core) {
        double d = phase[core] - phase[0];
        d -= kTwoPi * std::round(d / kTwoPi);
        phase[core] = phase[0] + d;
    }
    for(double p : phase) {
        mean += p;
    }
    mean /= static_cast<double>(kAdcCores);
    for(std::size_t core = 0; core < kAdcCores; ++core) {
        /* A sampling delay dt shifts the phase by +w*dt. */
        skew[core] = (phase[core] - mean) / (kTwoPi * cyclesPerSample);
    }
    return skew;
}

} // namespace freescope::dsp
