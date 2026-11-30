#pragma once

#include "fixed.hpp"

namespace freescope::format {

using FormattedText = FixedString<63>;

FormattedText voltage(double volts);
FormattedText time(double seconds);
FormattedText frequency(double hertz);
FormattedText divisions(double value);
FormattedText sampleRate(double samplesPerSecond);
FormattedText recordLength(double points);

} // namespace freescope::format
