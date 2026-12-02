#pragma once

#include "scope_model.hpp"

#include <cstddef>

namespace freescope::amp {

/* Serialises the native ScopeModel view-model (status header, toolbar, signal cards, activators,
   navigation, dialog with dropdown options, result table, axis labels, diagram sets) into compact
   JSON so the Web client renders the exact same strings/states as the on-board UI.  Heap free.
   Returns the JSON length, or 0 when `capacity` is too small. */
std::size_t buildUiJson(const ScopeModel& model, char* out, std::size_t capacity);

} // namespace freescope::amp
