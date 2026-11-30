#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::ui {

struct EmbeddedFont {
    const std::uint8_t* data;
    std::size_t size;
};

extern const EmbeddedFont barlowRegular;
extern const EmbeddedFont barlowMedium;

} // namespace freescope::ui
