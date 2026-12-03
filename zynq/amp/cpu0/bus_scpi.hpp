#pragma once

#include "scope_model.hpp"

namespace freescope::amp {

bool applyBusCommand(ScopeModel& model, const char* command, char* response, std::size_t capacity);

}
