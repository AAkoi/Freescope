#include "scope_format.hpp"

#include <cmath>
#include <cstdio>
#include <string_view>

namespace freescope::format {
namespace {

FormattedText quantity(double value, std::string_view unit, int precision = 6, bool fixed = false)
{
    FormattedText result;
    const char* numberFormat = fixed ? "%.*f %.*s" : "%.*g %.*s";
    result.format(numberFormat, precision, value == 0.0 ? 0.0 : value,
                  static_cast<int>(unit.size()), unit.data());
    return result;
}

bool atLeast(double value, double threshold)
{
    return std::abs(value) >= threshold * (1.0 - 1e-12);
}

} // namespace

FormattedText voltage(double volts)
{
    return volts == 0.0 || atLeast(volts, 1.0) ? quantity(volts, "V") : quantity(volts * 1e3, "mV");
}

FormattedText time(double seconds)
{
    if(seconds == 0.0 || atLeast(seconds, 1.0)) {
        return quantity(seconds, "s");
    }
    if(atLeast(seconds, 1e-3)) {
        return quantity(seconds * 1e3, "ms");
    }
    if(atLeast(seconds, 1e-6)) {
        return quantity(seconds * 1e6, u8"\u00B5s");
    }
    return quantity(seconds * 1e9, "ns");
}

FormattedText frequency(double hertz)
{
    if(atLeast(hertz, 1e9)) {
        return quantity(hertz / 1e9, "GHz", 3, true);
    }
    if(atLeast(hertz, 1e6)) {
        return quantity(hertz / 1e6, "MHz", 3, true);
    }
    if(atLeast(hertz, 1e3)) {
        return quantity(hertz / 1e3, "kHz", 3, true);
    }
    return quantity(hertz, "Hz");
}

FormattedText divisions(double value)
{
    return quantity(value, "div");
}

FormattedText sampleRate(double samplesPerSecond)
{
    if(atLeast(samplesPerSecond, 1e9)) {
        return quantity(samplesPerSecond / 1e9, "GSa/s");
    }
    if(atLeast(samplesPerSecond, 1e6)) {
        return quantity(samplesPerSecond / 1e6, "MSa/s");
    }
    if(atLeast(samplesPerSecond, 1e3)) {
        return quantity(samplesPerSecond / 1e3, "kSa/s");
    }
    return quantity(samplesPerSecond, "Sa/s");
}

FormattedText recordLength(double points)
{
    if(atLeast(points, 1e6)) {
        return quantity(points / 1e6, "Mpts");
    }
    return atLeast(points, 1e3) ? quantity(points / 1e3, "kpts") : quantity(points, "pts");
}

} // namespace freescope::format
