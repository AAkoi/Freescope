#pragma once

#include <string_view>

#include "fixed.hpp"

namespace freescope::i18n {

/* Zero-allocation exact UI string translation (returns input verbatim when !chinese or unmapped). */
std::string_view tr(std::string_view text, bool chinese);

/* Translates both exact strings and parameterized oscilloscope labels (e.g. "Capture Ref (C2)",
   "Slot 1", "Average 4", "Hist 12", "Ref C1", "Diagram Set 2", "C1 Frequency"). */
FixedString<95> trDynamic(std::string_view text, bool chinese);

} // namespace freescope::i18n
