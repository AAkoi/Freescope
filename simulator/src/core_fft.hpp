#pragma once

#include "scope_model.hpp"

namespace freescope {

bool calculateFft(const ScopeModel& model, double* bins, std::size_t capacity, SpectrumAxis& axis);

} // namespace freescope
