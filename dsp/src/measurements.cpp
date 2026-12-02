#include "measurements.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace freescope::dsp {
namespace {

constexpr std::size_t kBins = 128;

bool validInput(WaveformView w)
{
    if(!w.samples.data || w.samples.size == 0 || !(w.scale.voltsPerCode > 0.0) ||
       !std::isfinite(w.scale.voltsPerCode) || !std::isfinite(w.scale.offsetVolts)) {
        return false;
    }
    const double loV = w.scale.fromQ88(-32768.0);
    const double hiV = w.scale.fromQ88(32767.0);
    return std::isfinite(loV) && std::isfinite(hiV) && std::isfinite(hiV - loV) &&
        std::isfinite(loV * loV) && std::isfinite(hiV * hiV);
}

struct BlockSummary {
    int lo = 0;
    int hi = 0;
    double meanQ88 = 0.0;
    double varQ88 = 0.0;
};

// Single-pass shifted-integer (NEON-accelerated on ARMv7) min/max/mean/variance.
// Eliminates per-sample double divides and avoids catastrophic cancellation on DC-biased waveforms.
BlockSummary summarizeSamples(Span<const std::int16_t> samples)
{
    BlockSummary out;
    const std::size_t n = samples.size;
    const std::int16_t* data = samples.data;
    const std::int16_t q0 = data[0];
    int lo = q0;
    int hi = q0;
    std::size_t i = 0;
    double sumD = 0.0;
    double sumD2 = 0.0;

    // Process in chunks of up to 4096 samples so int64_t accumulators never overflow
    // (4096 * 65536^2 = 1.76e13 << INT64_MAX) and remain exact before double conversion.
    while(i < n) {
        const std::size_t chunkEnd = std::min(n, i + static_cast<std::size_t>(4096));
        std::int64_t cSum = 0;
        std::int64_t cSum2 = 0;
        for(; i < chunkEnd; ++i) {
            const int v = data[i];
            if(v < lo) lo = v;
            if(v > hi) hi = v;
            const std::int64_t d = static_cast<std::int64_t>(v) - static_cast<std::int64_t>(q0);
            cSum += d;
            cSum2 += d * d;
        }
        sumD += static_cast<double>(cSum);
        sumD2 += static_cast<double>(cSum2);
    }
    const double invN = 1.0 / static_cast<double>(n);
    const double meanD = sumD * invN;
    out.lo = lo;
    out.hi = hi;
    out.meanQ88 = static_cast<double>(q0) + meanD;
    out.varQ88 = std::max(0.0, sumD2 * invN - meanD * meanD);
    return out;
}

StateLevels stateLevels(WaveformView w, int lo, int hi)
{
    StateLevels levels{w.scale.fromQ88(hi), w.scale.fromQ88(lo), false};
    if(hi - lo < 256 || w.samples.size < 16) return levels;
    const double scale = static_cast<double>(kBins - 1) / (hi - lo);
    std::array<std::size_t, kBins> counts{};
    std::array<std::int64_t, kBins> sums{};
    for(int v : w.samples) {
        const auto bin = static_cast<std::size_t>((v - lo) * scale + 0.5);
        ++counts[bin];
        sums[bin] += v;
    }
    // A small neighborhood lets adjacent quantization codes form one state.
    std::array<std::size_t, kBins> density{};
    for(std::size_t i = 0; i < kBins; ++i) {
        density[i] = counts[i] + (i > 0 ? counts[i - 1] : 0) + (i + 1 < kBins ? counts[i + 1] : 0);
    }
    const auto lead = static_cast<std::size_t>(std::max_element(density.begin(), density.end()) - density.begin());
    std::size_t other = lead;
    std::size_t best = 0;
    for(std::size_t i = 0; i < kBins; ++i) {
        const auto distance = std::max(i, lead) - std::min(i, lead);
        if(distance >= kBins / 5 && density[i] > best) {
            best = density[i];
            other = i;
        }
    }
    // Smooth waveforms can have density peaks (sine endpoints), but their
    // peak neighborhoods contain a much smaller fraction of the record.
    if(best < std::max<std::size_t>(3, w.samples.size / 50) ||
       density[lead] + best < w.samples.size / 2) return levels;
    const auto center = [&](std::size_t bin) {
        std::int64_t sum = 0;
        for(std::size_t i = bin > 0 ? bin - 1 : 0; i <= std::min(bin + 1, kBins - 1); ++i) sum += sums[i];
        return w.scale.fromQ88(static_cast<double>(sum) / static_cast<double>(density[bin]));
    };
    return {center(std::max(lead, other)), center(std::min(lead, other)), true};
}

struct Mean {
    double sum = 0.0;
    std::size_t count = 0;
    void add(double value) { sum += value; ++count; }
    Measurement result(double scale = 1.0) const
    {
        return count > 0 ? Measurement{scale * sum / static_cast<double>(count), true} : Measurement{};
    }
};

struct Edges {
    Mean rise, fall, pos, neg, period, posDuty, negDuty;
    double firstRising = -1.0, firstFalling = -1.0, lastRising = -1.0, lastFalling = -1.0;
    double cycleStart = -1.0, cycleEnd = -1.0;
    std::size_t count = 0;
};

double crossing(double a, double b, double level, double right, bool rising)
{
    const bool crossed = rising ? a < level && b >= level : a > level && b <= level;
    return crossed ? right - (b - level) / (b - a) : -1.0;
}

Edges findEdges(WaveformView w, StateLevels levels, const MeasurementConfig& config)
{
    Edges e;
    const double amp = levels.top - levels.base;
    const double mid = w.scale.toQ88(levels.base + 0.5 * amp);
    const double low = w.scale.toQ88(levels.base + config.lowFraction * amp);
    const double high = w.scale.toQ88(levels.base + config.highFraction * amp);
    const double h = config.edgeHysteresisFraction * w.scale.toQ88(amp + w.scale.offsetVolts);
    double beginRise = -1.0, beginFall = -1.0;
    double pendingRise = -1.0, pendingFall = -1.0;
    double posWidth = -1.0, negWidth = -1.0;
    double a = w.samples[0];
    bool upArmed = a <= mid - h;
    bool downArmed = a >= mid + h;
    for(std::size_t i = 1; i < w.samples.size; ++i) {
        const double b = w.samples[i];
        const double index = static_cast<double>(i);
        const double loUp = crossing(a, b, low, index, true);
        const double hiDown = crossing(a, b, high, index, false);
        if(loUp >= 0.0) beginRise = loUp;
        if(hiDown >= 0.0) beginFall = hiDown;
        const double hiUp = crossing(a, b, high, index, true);
        const double loDown = crossing(a, b, low, index, false);
        if(hiUp >= 0.0 && beginRise >= 0.0) {
            e.rise.add(hiUp - beginRise);
            beginRise = -1.0;
        }
        if(loDown >= 0.0 && beginFall >= 0.0) {
            e.fall.add(loDown - beginFall);
            beginFall = -1.0;
        }
        if(b < low) beginRise = -1.0;
        if(b > high) beginFall = -1.0;

        const double up = crossing(a, b, mid, index, true);
        const double down = crossing(a, b, mid, index, false);
        if(up >= 0.0 && upArmed && pendingRise < 0.0) pendingRise = up;
        if(down >= 0.0 && downArmed && pendingFall < 0.0) pendingFall = down;
        if(b >= mid + h) {
            downArmed = true;
            pendingFall = -1.0;
            if(pendingRise >= 0.0) {
                const double t = pendingRise;
                if(e.firstRising < 0.0) e.firstRising = t;
                negWidth = e.lastFalling > e.lastRising ? t - e.lastFalling : -1.0;
                if(negWidth >= 0.0) e.neg.add(negWidth);
                if(e.lastRising >= 0.0) {
                    const double period = t - e.lastRising;
                    e.period.add(period);
                    if(posWidth >= 0.0 && negWidth >= 0.0) {
                        e.posDuty.add(posWidth / period);
                        e.negDuty.add(negWidth / period);
                    }
                }
                e.lastRising = t;
                ++e.count;
                pendingRise = -1.0;
                upArmed = false;
            }
        }
        if(b <= mid - h) {
            upArmed = true;
            pendingRise = -1.0;
            if(pendingFall >= 0.0) {
                const double t = pendingFall;
                if(e.firstFalling < 0.0) e.firstFalling = t;
                posWidth = e.lastRising > e.lastFalling ? t - e.lastRising : -1.0;
                if(posWidth >= 0.0) e.pos.add(posWidth);
                e.lastFalling = t;
                ++e.count;
                pendingFall = -1.0;
                downArmed = false;
            }
        }
        a = b;
    }
    e.cycleStart = e.firstRising;
    e.cycleEnd = e.lastRising;
    if(e.period.count == 0 && e.lastFalling > e.firstFalling) {
        e.period.add(e.lastFalling - e.firstFalling);
        e.cycleStart = e.firstFalling;
        e.cycleEnd = e.lastFalling;
        if(e.neg.count && e.pos.count) {
            e.posDuty.add(e.pos.sum / e.period.sum);
            e.negDuty.add(e.neg.sum / e.period.sum);
        }
    }
    return e;
}

struct Integral {
    double area = 0.0;
    double squareArea = 0.0;
};

Integral integrate(WaveformView w, double first, double last)
{
    Integral sum;
    const auto start = static_cast<std::size_t>(first);
    for(std::size_t i = start; i + 1 < w.samples.size && static_cast<double>(i) < last; ++i) {
        const double x = static_cast<double>(i);
        const double a = w.scale.fromQ88(w.samples[i]);
        const double b = w.scale.fromQ88(w.samples[i + 1]);
        const double from = std::max(first - x, 0.0);
        const double to = std::min(last - x, 1.0);
        const double u = a + from * (b - a);
        const double v = a + to * (b - a);
        sum.area += (to - from) * (u + v) * 0.5;
        sum.squareArea += (to - from) * (u * u + u * v + v * v) / 3.0;
    }
    return sum;
}

bool validThresholds(const MeasurementConfig& c)
{
    return c.minimumAmplitudeCodes >= 0.0 && std::isfinite(c.minimumAmplitudeCodes) &&
        c.lowFraction > 0.0 && c.highFraction < 1.0 && c.lowFraction < c.highFraction &&
        c.edgeHysteresisFraction > 0.0 && c.edgeHysteresisFraction < 0.5;
}

bool hasAmplitude(WaveformView w, StateLevels levels, const MeasurementConfig& c)
{
    const double amplitude = levels.top - levels.base;
    return amplitude > 0.0 && amplitude >= c.minimumAmplitudeCodes * w.scale.voltsPerCode;
}

double niceCeiling(double value)
{
    if(value <= 0.0) return 0.0;
    const double decade = std::pow(10.0, std::floor(std::log10(value)));
    const double mantissa = value / decade;
    return decade * (mantissa <= 1.0 ? 1.0 : mantissa <= 2.0 ? 2.0 : mantissa <= 5.0 ? 5.0 : 10.0);
}

} // namespace

StateLevels estimateStateLevels(WaveformView waveform)
{
    if(!validInput(waveform)) return {};
    const auto limits = std::minmax_element(waveform.samples.begin(), waveform.samples.end());
    return stateLevels(waveform, *limits.first, *limits.second);
}

Measurements measure(WaveformView w, const MeasurementConfig& c)
{
    Measurements m;
    if(!validInput(w)) {
        m.flags = Diagnostic::InsufficientData;
        return m;
    }
    const BlockSummary summary = summarizeSamples(w.samples);
    if(summary.lo <= kCodeMin * kQ88One) m.flags = m.flags | Diagnostic::ClippedLow;
    if(summary.hi >= kCodeMax * kQ88One) m.flags = m.flags | Diagnostic::ClippedHigh;
    m.levels = stateLevels(w, summary.lo, summary.hi);
    m.vmin = {w.scale.fromQ88(summary.lo), true};
    m.vmax = {w.scale.fromQ88(summary.hi), true};
    m.vpp = {m.vmax.value - m.vmin.value, true};
    m.vbase = {m.levels.base, true};
    m.vtop = {m.levels.top, true};
    m.vamp = {m.vtop.value - m.vbase.value, true};
    const double meanV = w.scale.fromQ88(summary.meanQ88);
    const double voltsPerQ88 = w.scale.voltsPerCode / static_cast<double>(kQ88One);
    const double acVarV = summary.varQ88 * voltsPerQ88 * voltsPerQ88;
    const double rmsV = std::sqrt(std::max(0.0, meanV * meanV + acVarV));
    const double acRmsV = std::sqrt(std::max(0.0, acVarV));
    if(std::isfinite(meanV)) m.mean = {meanV, true};
    if(std::isfinite(rmsV)) m.rms = {rmsV, true};
    if(std::isfinite(acRmsV)) m.acRms = {acRmsV, true};
    const double dt = w.samplePeriodSeconds;
    const bool timeValid = std::isfinite(dt) && dt > 0.0;
    if(w.samples.size < 2 || !timeValid) {
        m.flags = m.flags | Diagnostic::InsufficientData;
        return m;
    }
    m.area = {integrate(w, 0.0, static_cast<double>(w.samples.size - 1)).area * dt, true};
    if(!validThresholds(c)) {
        m.flags = m.flags | Diagnostic::InsufficientData;
        return m;
    }
    if(!hasAmplitude(w, m.levels, c)) {
        m.flags = m.flags | Diagnostic::LowAmplitude;
        return m;
    }
    m.overshootPosPct = {100.0 * (m.vmax.value - m.vtop.value) / m.vamp.value, true};
    m.overshootNegPct = {100.0 * (m.vbase.value - m.vmin.value) / m.vamp.value, true};
    const auto edges = findEdges(w, m.levels, c);
    m.edgeCount = {static_cast<double>(edges.count), true};
    if(edges.count == 0) m.flags = m.flags | Diagnostic::NoEdges;
    m.riseTime = edges.rise.result(dt);
    m.fallTime = edges.fall.result(dt);
    m.posWidth = edges.pos.result(dt);
    m.negWidth = edges.neg.result(dt);
    m.posDuty = edges.posDuty.result(100.0);
    m.negDuty = edges.negDuty.result(100.0);
    m.period = edges.period.result(dt);
    if(m.period.valid) {
        m.frequency = {1.0 / m.period.value, true};
        const double duration = edges.cycleEnd - edges.cycleStart;
        const auto area = integrate(w, edges.cycleStart, edges.cycleEnd);
        m.cycleArea = {area.area * dt, true};
        m.cycleMean = {area.area / duration, true};
        m.cycleRms = {std::sqrt(area.squareArea / duration), true};
    }
    else m.flags = m.flags | Diagnostic::InsufficientCycles;
    return m;
}

ChannelTiming measureChannelTiming(WaveformView a, WaveformView b, bool rising, const MeasurementConfig& c)
{
    ChannelTiming result;
    if(!validInput(a) || !validInput(b) || a.samples.size < 2 || b.samples.size < 2 ||
       !(a.samplePeriodSeconds > 0.0 && b.samplePeriodSeconds > 0.0) ||
       !std::isfinite(a.startSeconds) || !std::isfinite(b.startSeconds) ||
       !std::isfinite(a.samplePeriodSeconds) || !std::isfinite(b.samplePeriodSeconds) || !validThresholds(c)) {
        result.flags = Diagnostic::InsufficientData;
        return result;
    }
    const auto la = estimateStateLevels(a);
    const auto lb = estimateStateLevels(b);
    if(!hasAmplitude(a, la, c) || !hasAmplitude(b, lb, c)) {
        result.flags = Diagnostic::LowAmplitude;
        return result;
    }
    const auto ea = findEdges(a, la, c);
    const auto eb = findEdges(b, lb, c);
    const double ia = rising ? ea.firstRising : ea.firstFalling;
    const double ib = rising ? eb.firstRising : eb.firstFalling;
    if(ia < 0.0 || ib < 0.0) {
        result.flags = Diagnostic::NoEdges;
        return result;
    }
    double delay = b.startSeconds - a.startSeconds + ib * b.samplePeriodSeconds - ia * a.samplePeriodSeconds;
    const auto period = ea.period.result(a.samplePeriodSeconds);
    if(period.valid) {
        delay = std::remainder(delay, period.value);
        result.phaseDegrees = {-360.0 * delay / period.value, true};
    }
    else result.flags = Diagnostic::InsufficientCycles;
    result.delay = {delay, true};
    return result;
}

void StatsAccumulator::add(double value)
{
    if(!std::isfinite(value) || count_ == UINT64_MAX) return;
    current_ = value;
    min_ = count_ == 0 ? value : std::min(min_, value);
    max_ = count_ == 0 ? value : std::max(max_, value);
    ++count_;
    const double delta = value - mean_;
    mean_ += delta / static_cast<double>(count_);
    m2_ += delta * (value - mean_);
}

double StatsAccumulator::stddev() const
{
    return count_ > 0 ? std::sqrt(std::max(0.0, m2_ / static_cast<double>(count_))) : 0.0;
}

bool waveformMath(MathOperation op, Span<const double> a, Span<const double> b,
                  double dt, Span<double> out, std::size_t movingPoints)
{
    const bool binary = op == MathOperation::Add || op == MathOperation::Subtract || op == MathOperation::Multiply;
    if(a.empty() || !a.data || !out.data || out.size < a.size || (binary && (!b.data || b.size != a.size))) return false;
    if((op == MathOperation::Derivative || op == MathOperation::Integrate) && !(dt > 0.0 && std::isfinite(dt))) return false;
    if(op == MathOperation::Derivative) {
        if(a.size < 2) return false;
        double previous = a[0];
        double current = a[1];
        out[0] = (current - previous) / dt;
        for(std::size_t i = 1; i + 1 < a.size; ++i) {
            const double next = a[i + 1];
            out[i] = (next - previous) / (2.0 * dt);
            previous = current;
            current = next;
        }
        out[a.size - 1] = (current - previous) / dt;
        return true;
    }
    if(op == MathOperation::Integrate) {
        double previous = a[0];
        double total = 0.0;
        out[0] = 0.0;
        for(std::size_t i = 1; i < a.size; ++i) {
            const double current = a[i];
            total += (previous + current) * 0.5 * dt;
            out[i] = total;
            previous = current;
        }
        return true;
    }
    if(op == MathOperation::MovingAverage) {
        if(movingPoints == 0 || out.data == a.data) return false;
        double sum = 0.0;
        for(std::size_t i = 0; i < a.size; ++i) {
            sum += a[i];
            if(i >= movingPoints) sum -= a[i - movingPoints];
            out[i] = sum / static_cast<double>(std::min(i + 1, movingPoints));
        }
        return true;
    }
    for(std::size_t i = 0; i < a.size; ++i) {
        switch(op) {
            case MathOperation::Add: out[i] = a[i] + b[i]; break;
            case MathOperation::Subtract: out[i] = a[i] - b[i]; break;
            case MathOperation::Multiply: out[i] = a[i] * b[i]; break;
            case MathOperation::Invert: out[i] = -a[i]; break;
            default: return false;
        }
    }
    return true;
}

AutoSetup estimateAutoSetup(WaveformView w, double verticalDivisions, double horizontalDivisions)
{
    if(!(verticalDivisions > 0.0 && horizontalDivisions > 0.0)) return {};
    const auto m = measure(w);
    if(!m.vpp.valid || !std::isfinite(w.samplePeriodSeconds) || w.samplePeriodSeconds <= 0.0) return {};
    const double mid = 0.5 * (m.vtop.value + m.vbase.value);
    const double span = m.period.valid ? 2.5 * m.period.value :
        static_cast<double>(w.samples.size) * w.samplePeriodSeconds;
    return {niceCeiling(std::max(m.vpp.value, 8.0 * w.scale.voltsPerCode) / (0.8 * verticalDivisions)),
            -mid, niceCeiling(span / horizontalDivisions), mid, true};
}

} // namespace freescope::dsp
