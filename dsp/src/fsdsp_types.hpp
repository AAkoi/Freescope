#pragma once

/*
 * Freescope DSP shared types.
 *
 * Everything under dsp/src is freestanding C++17: no heap, no exceptions,
 * no RTTI, no iostream and no file I/O.  The same sources build for the
 * desktop simulator and for the Zynq-7020 bare-metal target.
 *
 * Sample formats
 *   raw ADC byte        uint8_t, offset binary (or two's complement) as sent on LVDS
 *   calibrated code     int8_t, -128..127, output of the PL calibration stage
 *   record point        int16_t, ADC code in Q8.8 (code * 256).  HighRes and
 *                       averaging keep the extra fractional bits here.
 */

#include <cstddef>
#include <cstdint>

namespace freescope::dsp {

using SampleIndex = std::int64_t;

template <typename T>
struct Span {
    T* data = nullptr;
    std::size_t size = 0;

    constexpr Span() = default;
    constexpr Span(T* pointer, std::size_t count) : data(pointer), size(count) {}
    T& operator[](std::size_t index) const { return data[index]; }
    T* begin() const { return data; }
    T* end() const { return size == 0 ? data : data + size; }
    bool empty() const { return size == 0; }
};

constexpr int kAdcBits = 8;
constexpr int kCodeMin = -128;
constexpr int kCodeMax = 127;
constexpr int kQ88Shift = 8;
constexpr std::int32_t kQ88One = 256;

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

/* Probe-tip volts <-> ADC code. */
struct VoltScale {
    double voltsPerCode = 1.0 / 128.0;
    double offsetVolts = 0.0;   /* probe-tip volts at code 0 */

    double fromCode(double code) const { return code * voltsPerCode + offsetVolts; }
    double fromQ88(double q88) const { return q88 * (voltsPerCode / 256.0) + offsetVolts; }
    double toCode(double volts) const { return (volts - offsetVolts) / voltsPerCode; }
    double toQ88(double volts) const { return toCode(volts) * 256.0; }
};

template <typename T>
constexpr T clampValue(T value, T low, T high)
{
    return value < low ? low : (value > high ? high : value);
}

constexpr std::int8_t saturateCode(std::int32_t value)
{
    return static_cast<std::int8_t>(value < kCodeMin ? kCodeMin : (value > kCodeMax ? kCodeMax : value));
}

constexpr std::int16_t saturateInt16(std::int64_t value)
{
    return static_cast<std::int16_t>(value < -32768 ? -32768 : (value > 32767 ? 32767 : value));
}

/* Floor division for a positive divisor. */
constexpr SampleIndex floorDiv(SampleIndex a, SampleIndex b)
{
    const SampleIndex q = a / b;
    return (a % b != 0 && a < 0) ? q - 1 : q;
}

/* Round-half-up division for a positive divisor. */
constexpr std::int64_t roundDiv(std::int64_t a, std::int64_t b)
{
    const auto remainder = a % b;
    return a / b + (remainder >= b - b / 2 ? 1 : (remainder < -(b / 2) ? -1 : 0));
}

} // namespace freescope::dsp
